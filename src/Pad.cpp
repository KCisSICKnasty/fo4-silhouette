#include "Pad.h"

#include <unordered_set>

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

		// While the window is open it owns the pad, and Esc and Tab: the game's menu controls see none of them. Fo4-mcp's
		// pad test (12-22): the window had none of the game's menu context, yet the game still read the pad and the keys
		// in its own handlers -- B opened the Pip-Boy (Quartermaster 1.6.2), LT closed the window, Esc closed it AND
		// opened the pause menu. A button pressed while it was open is kept from the game until it is let go, so the
		// press that closed the window does not act after (the Pip-Boy opens on B's release). Esc and Tab are the
		// window's Cancel, sent from here: the movie may never see a key the game's controls did not pass on.
		constexpr std::uint32_t kEsc = 0x1B;  // keyboard idCodes are Windows VK codes
		constexpr std::uint32_t kTab = 0x09;
		std::unordered_set<std::uint64_t> g_held;  // (device << 32 | code) pressed while open, not yet let go

		std::uint64_t KeyOf(const RE::ButtonEvent& a_button)
		{
			return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(a_button.device.get())) << 32) |
			       static_cast<std::uint32_t>(a_button.idCode);
		}

		bool IsPad(const RE::InputEvent* a_event)
		{
			return a_event->device.get() == RE::INPUT_DEVICE::kGamepad;
		}

		bool IsCancelKey(const RE::ButtonEvent& a_button)
		{
			const auto code = static_cast<std::uint32_t>(a_button.idCode);
			return a_button.device.get() == RE::INPUT_DEVICE::kKeyboard && (code == kEsc || code == kTab);
		}

		// Whether the game's menu controls must not see this event.
		bool Eat(const RE::InputEvent* a_event, bool a_open)
		{
			if (const auto* button = a_event->As<RE::ButtonEvent>()) {
				const auto key = KeyOf(*button);
				const bool ours = IsPad(a_event) || IsCancelKey(*button);
				if (a_open && ours) {
					if (button->value != 0.0F) {
						g_held.insert(key);
					} else {
						g_held.erase(key);
					}
					return true;
				}
				if (g_held.contains(key)) {
					if (button->value == 0.0F) {
						g_held.erase(key);
					}
					return true;
				}
				return false;
			}
			return a_open && IsPad(a_event);  // the sticks
		}

		void Hook(RE::BSInputEventReceiver* a_this, const RE::InputEvent* a_queue)
		{
			const bool open = g_open.load(std::memory_order_acquire);
			if (a_queue && open) {
				for (auto* e = a_queue; e; e = e->next) {
					if (const auto* button = e->As<RE::ButtonEvent>()) {
						if (!button->QJustPressed()) {
							continue;
						}
						if (IsPad(e)) {
							if (const auto control = ControlOf(static_cast<std::uint32_t>(button->idCode) & 0xFFFF); !control.empty()) {
								Send(control);
							}
						} else if (IsCancelKey(*button)) {
							Send("Cancel"sv);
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
			// What is eaten is unlinked for the game's menu controls only and linked back after: the queue is the game's.
			const RE::InputEvent*                                    head = a_queue;
			std::vector<std::pair<RE::InputEvent*, RE::InputEvent*>> relink;  // (the event before it, it)
			if (a_queue && (open || !g_held.empty())) {
				RE::InputEvent* prev = nullptr;
				for (auto* e = const_cast<RE::InputEvent*>(a_queue); e;) {
					auto* next = e->next;
					if (Eat(e, open)) {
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
