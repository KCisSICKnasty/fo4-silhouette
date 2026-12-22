#pragma once

namespace SH::Pad
{
	// 0.6.5, the gamepad for the picker window (Dudu 12-22: every mod gamepad friendly). The window is registered
	// without the menu input context (S-79, 0.3.1: with it a player could click nothing), so the game never hands its
	// movie the pad's menu controls. Every key, mouse and pad event passes MenuControls first, menu or not: while the
	// window is open, the pad's buttons and the left stick go to the panel (Menu_mc.PadEvent), and B is kept from
	// the game's menus (it opens the Pip-Boy). Quartermaster's Pad.cpp, live since its 1.6.2, is the pattern.
	// Called once the game's data is ready; a second call does nothing.
	void Install();

	// "pad: yes/no" for the status line.
	std::string Status();
}
