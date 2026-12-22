#include "Pad.h"

namespace SH::Pad
{
	namespace
	{
		using InputFn = void(RE::BSInputEventReceiver*, const RE::InputEvent*);
		std::atomic<InputFn*> g_original{ nullptr };

		constexpr auto kMenu = "SilhouetteMenu"sv;

		// Whether the window is open, from the UI's open/close events: no menu lookup on every input queue (a
		// per-frame GetMenuOpen holds the menu and has torn others down, Tacticool 12-04).
		std::atomic<bool> g_open{ false };

		struct MenuSink final : RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent& a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event.menuName == kMenu) {
					g_open.store(a_event.opening, std::memory_order_release);
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
		MenuSink g_menuSink;

		// The left stick: past the dead zone is one step, held it repeats (the Pip-Boy's pace).
		constexpr float  kStickOn = 0.55F;
		constexpr float  kStickOff = 0.35F;
		constexpr double kFirstRepeat = 0.40;
		constexpr double kRepeat = 0.16;
		std::string_view g_stickDir;
		double           g_stickNext = 0.0;

		double Now()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		// A pad button's XInput mask (the triggers are 9 and 10) as the panel's control name.
		std::string_view ControlOf(std::uint32_t a_mask)
		{
			switch (a_mask) {
			case 0x0001: return "Up"sv;
			case 0x0002: return "Down"sv;
			case 0x0004: return "Left"sv;
			case 0x0008: return "Right"sv;
			case 0x1000: return "Accept"sv;
			case 0x2000: return "Cancel"sv;
			case 0x4000: return "XButton"sv;
			case 0x8000: return "YButton"sv;
			case 0x0100: return "LShoulder"sv;
			case 0x0200: return "RShoulder"sv;
			case 0x0009: return "LTrigger"sv;
			case 0x000A: return "RTrigger"sv;
			default:     return {};
			}
		}

		// To the panel on the UI thread: Menu_mc.PadEvent(control).
		void Send(std::string_view a_control)
		{
			const auto* tasks = F4SE::GetTaskInterface();
			if (!tasks) {
				return;
			}
			tasks->AddUITask([control = std::string{ a_control }] {
				const auto* ui = RE::UI::GetSingleton();
				const auto  menu = ui ? ui->GetMenu(RE::BSFixedString{ kMenu }) : nullptr;
				if (!menu || !menu->menuObj.IsObject()) {
					return;
				}
				const RE::Scaleform::GFx::Value arg{ control.c_str() };
				menu->menuObj.Invoke("PadEvent", nullptr, &arg, 1);
			});
		}

		void Stick(const RE::ThumbstickEvent& a_stick)
		{
			const float x = a_stick.xValue;
			const float y = a_stick.yValue;
			std::string_view dir;
			if (std::max(std::abs(x), std::abs(y)) >= (g_stickDir.empty() ? kStickOn : kStickOff)) {
				dir = std::abs(y) >= std::abs(x) ? (y > 0 ? "Up"sv : "Down"sv) : (x > 0 ? "Right"sv : "Left"sv);
			}
			const double now = Now();
			if (dir != g_stickDir) {
				g_stickDir = dir;
				if (!dir.empty()) {
					Send(dir);
					g_stickNext = now + kFirstRepeat;
				}
			} else if (!dir.empty() && now >= g_stickNext) {
				Send(dir);
				g_stickNext = now + kRepeat;
			}
		}

		// B is the game's Pip-Boy button, and the window leaves the game's menus on (Esc still closes it): the Pip-Boy
		// would open over the window (Quartermaster 1.6.2, aoinanaya). While the window is open, and after it closed on
		// B until that B is let go (the Pip-Boy opens on the release), the game's menu controls never see B.
		constexpr std::uint32_t kB = 0x2000;
		bool                    g_eatB = false;

		bool IsPadB(const RE::InputEvent* a_event)
		{
			const auto* button = a_event->As<RE::ButtonEvent>();
			return button && button->device.get() == RE::INPUT_DEVICE::kGamepad && (static_cast<std::uint32_t>(button->idCode) & 0xFFFF) == kB;
		}

		void Hook(RE::BSInputEventReceiver* a_this, const RE::InputEvent* a_queue)
		{
			const bool open = g_open.load(std::memory_order_acquire);
			if (a_queue && open) {
				for (auto* e = a_queue; e; e = e->next) {
					if (const auto* button = e->As<RE::ButtonEvent>()) {
						if (button->device.get() == RE::INPUT_DEVICE::kGamepad && button->QJustPressed()) {
							if (const auto control = ControlOf(static_cast<std::uint32_t>(button->idCode) & 0xFFFF); !control.empty()) {
								Send(control);
							}
						}
					} else if (const auto* stick = e->As<RE::ThumbstickEvent>()) {
						if (stick->idCode == RE::ThumbstickEvent::kLeft) {
							Stick(*stick);
						}
					}
				}
			} else {
				g_stickDir = {};
			}
			auto* original = g_original.load(std::memory_order_acquire);
			if (!original) {
				return;
			}
			bool releasedB = false;
			for (auto* e = a_queue; e; e = e->next) {
				if (IsPadB(e)) {
					if (e->As<RE::ButtonEvent>()->value != 0.0F) {
						g_eatB = g_eatB || open;
					} else {
						releasedB = true;
					}
				}
			}
			// B is unlinked for the game's menu controls only and linked back after: the queue is the game's.
			const RE::InputEvent*                                    head = a_queue;
			std::vector<std::pair<RE::InputEvent*, RE::InputEvent*>> relink;  // (the event before B, B)
			if ((g_eatB || open) && a_queue) {
				RE::InputEvent* prev = nullptr;
				for (auto* e = const_cast<RE::InputEvent*>(a_queue); e;) {
					auto* next = e->next;
					if (IsPadB(e)) {
						if (prev) {
							relink.emplace_back(prev, e);
							prev->next = next;
						} else {
							head = next;
						}
					} else {
						prev = e;
					}
					e = next;
				}
			}
			if (releasedB) {
				g_eatB = false;
			}
			if (head) {
				original(a_this, head);
			}
			for (auto it = relink.rbegin(); it != relink.rend(); ++it) {
				it->first->next = it->second;
			}
		}

		std::atomic<bool> g_menuOn{ false };
	}

	void Install()
	{
		if (!g_menuOn.load()) {
			if (auto* ui = RE::UI::GetSingleton()) {
				ui->RegisterSink<RE::MenuOpenCloseEvent>(&g_menuSink);
				g_menuOn.store(true);
			} else {
				logger::warn("pad: no UI yet - the window takes the mouse and keyboard only");
				return;
			}
		}
		if (g_original.load()) {
			return;
		}
		auto* controls = RE::MenuControls::GetSingleton();
		if (!controls) {
			logger::warn("pad: the game's menu controls are missing - the window takes the mouse and keyboard only");
			return;
		}
		// MenuControls' receiver vtable, slot 0 (as Quartermaster and VATS Bullets): the original is stored BEFORE the
		// slot is written, so an event landing in between never calls address 0. Another mod hooked there first is
		// simply the original we call.
		REL::Relocation<std::uintptr_t> vtbl{ *reinterpret_cast<std::uintptr_t*>(static_cast<RE::BSInputEventReceiver*>(controls)) };
		g_original.store(*reinterpret_cast<InputFn**>(vtbl.address()), std::memory_order_release);
		vtbl.write_vfunc(0, &Hook);
		logger::info("pad: the picker window reads the gamepad");
	}

	std::string Status()
	{
		return std::format("pad: {}", g_original.load() && g_menuOn.load() ? "yes"sv : "no"sv);
	}
}
