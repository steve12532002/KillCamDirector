#include "PCH.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>

#include "SKSEMenuFramework.h"
#include "Glyph.h"
#include "Input.h"

#include "Core.h"
#include "Settings.h"

#include <set>

namespace Zan::UI
{
	namespace
	{
		using ImGuiMCP::ImVec2;

		// Calls a_fn(row, colStart, colEnd) for every horizontal run of the built-in 惡 bitmap
		template <class F>
		void ForEachRun(F&& a_fn)
		{
			for (int row = 0; row < Glyph::kSize; ++row) {
				const char* line = Glyph::kMark[row];
				for (int col = 0; col < Glyph::kSize;) {
					if (line[col] != '#') {
						++col;
						continue;
					}
					int end = col;
					while (end < Glyph::kSize && line[end] == '#') {
						++end;
					}
					a_fn(row, col, end);
					col = end;
				}
			}
		}

		// one flat layer of the glyph, grown by a_grow and lifted by a_lift (flames rise)
		void DrawLayer(ImGuiMCP::ImDrawList* a_dl, float a_x, float a_y, float a_px, float a_grow, float a_lift, ImGuiMCP::ImU32 a_col)
		{
			ForEachRun([&](int row, int col, int end) {
				ImGuiMCP::ImDrawListManager::AddRectFilled(a_dl,
					ImVec2{ a_x + col * a_px - a_grow, a_y + row * a_px - a_grow - a_lift },
					ImVec2{ a_x + end * a_px + a_grow, a_y + (row + 1) * a_px + a_grow * 0.4f - a_lift }, a_col, 0.0f, 0);
			});
		}

		int A(float a) { return std::clamp(static_cast<int>(a), 0, 255); }

		// A burning 惡: flickering glow, a dark rim, a body in the marker colour with heat waves running up it,
		// and embers rising off it.
		void DrawMark(ImGuiMCP::ImDrawList* a_dl, float a_x, float a_y, float a_size, float a_t, float a_seed)
		{
			auto&       s = Settings::Get();
			const float px = a_size / Glyph::kSize;
			const float t = a_t + a_seed;
			const float fl = 0.78f + 0.22f * (0.6f * std::sin(t * 7.0f) + 0.4f * std::sin(t * 17.3f));  // flicker

			DrawLayer(a_dl, a_x, a_y, px, a_size * 0.075f, a_size * 0.04f * (1.0f + 0.5f * std::sin(t * 5.0f)), IM_COL32(200, 30, 0, A(40 * fl)));
			DrawLayer(a_dl, a_x, a_y, px, a_size * 0.045f, a_size * 0.02f, IM_COL32(255, 70, 0, A(60 * fl)));
			DrawLayer(a_dl, a_x, a_y, px, a_size * 0.015f, 0.0f, IM_COL32(25, 0, 0, 230));

			ForEachRun([&](int row, int col, int end) {
				float k = static_cast<float>(row) / (Glyph::kSize - 1);
				float w = std::pow(0.5f + 0.5f * std::sin(t * 9.0f - row * 0.45f), 4.0f);
				float heat = std::min(1.0f, k * 0.35f + w * 0.55f);
				int   r = static_cast<int>(s.markerR + (255 - s.markerR) * heat);
				int   g = static_cast<int>(s.markerG + (225 - s.markerG) * heat);
				int   b = static_cast<int>(s.markerB + (120 - s.markerB) * heat);
				ImGuiMCP::ImDrawListManager::AddRectFilled(a_dl, ImVec2{ a_x + col * px, a_y + row * px },
					ImVec2{ a_x + end * px, a_y + (row + 1) * px }, IM_COL32(A(r), A(g), A(b), A(255 * fl)), 0.0f, 0);
			});

			for (int i = 0; i < 7; ++i) {
				float ph = std::fmod(t * 0.6f + i * 0.37f, 1.0f);
				float cx = a_x + a_size * 0.5f + a_size * 0.42f * std::sin(i * 12.9f + t * 1.3f);
				float cy = a_y + a_size * (0.95f - ph * 1.25f);
				float rad = a_size * 0.03f * (1.0f - ph) + 0.5f;
				ImGuiMCP::ImDrawListManager::AddCircleFilled(a_dl, ImVec2{ cx, cy }, rad, IM_COL32(255, 170, 60, A(220 * (1.0f - ph))), 8);
			}
		}

		void __stdcall DrawMarkers()
		{
			auto& s = Settings::Get();
			if (!s.enabled || !s.markerEnabled || SKSEMenuFramework::IsAnyBlockingWindowOpened()) {
				return;
			}
			auto markers = Core::Get().Markers();
			auto io = ImGuiMCP::GetIO();
			if (markers.empty() || !io) {
				return;
			}
			float w = io->DisplaySize.x, h = io->DisplaySize.y;
			auto  dl = ImGuiMCP::GetForegroundDrawList();
			float t = static_cast<float>(std::fmod(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), 10000.0));
			int   i = 0;
			for (auto& m : markers) {
				float x = m.x * w + s.markerOffsetX - s.markerSize * 0.5f;
				float y = m.y * h + s.markerOffsetY - s.markerSize * 0.5f;
				DrawMark(dl, x, y, s.markerSize, t, 1.7f * i++);
			}
		}

		// The menu framework swallows game input while it is open, so the new key is read
		// straight from Windows while the Settings page is being drawn.
		std::array<bool, 256> g_prevDown{};

		std::uint32_t VkToCode(int a_vk)
		{
			switch (a_vk) {
			case VK_RBUTTON: return 257;
			case VK_MBUTTON: return 258;
			case VK_XBUTTON1: return 259;
			case VK_XBUTTON2: return 260;
			default: break;
			}
			UINT sc = ::MapVirtualKeyW(static_cast<UINT>(a_vk), MAPVK_VK_TO_VSC_EX);
			if (!sc) {
				return 0;
			}
			std::uint32_t code = sc & 0xFF;
			if ((sc & 0xFF00) == 0xE000) {
				code |= 0x80;
			}
			// keys Windows reports without the extended bit but DirectInput keeps apart
			switch (a_vk) {
			case VK_RCONTROL: return 0x9D;
			case VK_RMENU: return 0xB8;
			case VK_DIVIDE: return 0xB5;
			case VK_INSERT: return 0xD2;
			case VK_DELETE: return 0xD3;
			case VK_HOME: return 0xC7;
			case VK_END: return 0xCF;
			case VK_PRIOR: return 0xC9;
			case VK_NEXT: return 0xD1;
			case VK_UP: return 0xC8;
			case VK_DOWN: return 0xD0;
			case VK_LEFT: return 0xCB;
			case VK_RIGHT: return 0xCD;
			default: return code;
			}
		}

		void SnapshotKeys()
		{
			for (int vk = 1; vk < 256; ++vk) {
				g_prevDown[vk] = (::GetAsyncKeyState(vk) & 0x8000) != 0;
			}
		}

		std::chrono::steady_clock::time_point g_lastPoll{};

		void PollCapture(Settings& s)
		{
			// page was closed and reopened mid-capture: don't take the key that reopened the menu
			auto now = std::chrono::steady_clock::now();
			bool stale = now - g_lastPoll > std::chrono::milliseconds(500);
			g_lastPoll = now;
			if (stale) {
				SnapshotKeys();
				return;
			}
			for (int vk = 1; vk < 256; ++vk) {
				bool down = (::GetAsyncKeyState(vk) & 0x8000) != 0;
				bool pressed = down && !g_prevDown[vk];
				g_prevDown[vk] = down;
				if (!pressed) {
					continue;
				}
				// left mouse clicks the UI; generic shift/ctrl/alt duplicate their left/right versions
				if (vk == VK_LBUTTON || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) {
					continue;
				}
				if (vk == VK_ESCAPE) {
					Input::CancelCapture();
					return;
				}
				if (auto code = VkToCode(vk)) {
					s.executeKey = code;
					s.Save();
					Input::CancelCapture();
					return;
				}
			}
		}

		void __stdcall RenderSettings()
		{
			auto& s = Settings::Get();
			auto& core = Core::Get();
			bool  changed = false;
			changed |= ImGuiMCP::Checkbox("Enabled", &s.enabled);

			ImGuiMCP::SeparatorText("Execute");
			ImGuiMCP::Text("Execute key: %s  (code %u)", Input::KeyName(s.executeKey), s.executeKey);
			ImGuiMCP::SameLine();
			if (Input::IsCapturing()) {
				PollCapture(s);
				if (ImGuiMCP::Button("Press any key... (Esc = cancel)")) {
					Input::CancelCapture();
				}
			} else if (ImGuiMCP::Button("Change key")) {
				SnapshotKeys();
				g_lastPoll = std::chrono::steady_clock::now();
				Input::BeginCapture();
			}
			float pct = s.healthThreshold * 100.0f;
			if (ImGuiMCP::SliderFloat("Executable below health", &pct, 5.0f, 60.0f, "%.0f%%")) {
				s.healthThreshold = pct / 100.0f;
				changed = true;
			}
			changed |= ImGuiMCP::SliderFloat("Range", &s.range, 120.0f, 500.0f, "%.0f units");
			changed |= ImGuiMCP::SliderFloat("Aim cone", &s.cone, 20.0f, 180.0f, "%.0f deg");
			changed |= ImGuiMCP::Checkbox("Creatures too (creature killmoves only)", &s.creatures);
			changed |= ImGuiMCP::Checkbox("Sneaking and unseen: execute at any health (sneak killmoves only)", &s.sneakExecute);
			ImGuiMCP::SeparatorText("Dismemberment (Flesh and Steel)");
			if (!GetModuleHandleW(L"Dismemberment.dll")) {
				ImGuiMCP::TextDisabled("Flesh and Steel is not installed");
			}
			changed |= ImGuiMCP::Checkbox("Cut a limb or the head of the victim", &s.dismember);
			{
				float pct = s.dismemberChance * 100.0f;
				if (ImGuiMCP::SliderFloat("Chance", &pct, 0.0f, 100.0f, "%.0f%%")) {
					s.dismemberChance = pct / 100.0f;
					changed = true;
				}
				float head = s.decapShare * 100.0f;
				if (ImGuiMCP::SliderFloat("Of those: the head", &head, 0.0f, 100.0f, "%.0f%%")) {
					s.decapShare = head / 100.0f;
					changed = true;
				}
			}
			changed |= ImGuiMCP::Checkbox("Bring the enemy to you (you are not dragged into place)", &s.pullIn);
			if (ImGuiMCP::Button("Test: random killmove on the nearest enemy (any health)")) {
				core.Test();
			}

			ImGuiMCP::SeparatorText("Random");
			ImGuiMCP::TextWrapped("A source is drawn by these weights, then an animation from it. Equal weights = each source equally often.");
			changed |= ImGuiMCP::SliderInt("Vanilla & others", &s.weightVanilla, 0, 10);
			changed |= ImGuiMCP::SliderInt("Low-blow", &s.weightLowBlow, 0, 10);
			changed |= ImGuiMCP::SliderInt("Thicc Thighs", &s.weightThicc, 0, 10);
			changed |= ImGuiMCP::SliderInt("Don't repeat the last", &s.noRepeat, 0, 20, "%d animations");

			ImGuiMCP::SeparatorText("Marker");
			changed |= ImGuiMCP::Checkbox("Show the marker", &s.markerEnabled);
			changed |= ImGuiMCP::SliderFloat("Size", &s.markerSize, 12.0f, 160.0f, "%.0f px");
			changed |= ImGuiMCP::SliderFloat("Offset right", &s.markerOffsetX, -200.0f, 200.0f, "%.0f px");
			changed |= ImGuiMCP::SliderFloat("Offset down", &s.markerOffsetY, -200.0f, 200.0f, "%.0f px");
			changed |= ImGuiMCP::SliderFloat("Height above head", &s.markerHeight, -40.0f, 120.0f, "%.0f");
			changed |= ImGuiMCP::SliderInt("Red", &s.markerR, 0, 255);
			changed |= ImGuiMCP::SliderInt("Green", &s.markerG, 0, 255);
			changed |= ImGuiMCP::SliderInt("Blue", &s.markerB, 0, 255);

			ImGuiMCP::SeparatorText("Status");
			{
				int c[kSourceCount]{}, creatures = 0;
				for (auto& a : core.Animations()) {
					c[a.source]++;
					creatures += a.creature;
				}
				ImGuiMCP::Text("Animations: %d vanilla & others, %d Low-blow, %d Thicc Thighs (%d for creatures)", c[kVanilla], c[kLowBlow],
					c[kThicc], creatures);
			}
			ImGuiMCP::TextWrapped("Last: %s", core.LastResult().empty() ? "-" : core.LastResult().c_str());
			if (auto km = core.LastPlayed(); km && !core.IsBlocked(km)) {
				if (ImGuiMCP::Button("Block the last one (broken / T-pose)")) {
					core.Block(km);
				}
			}
			if (core.BlockedCount() > 0) {
				char label[64];
				std::snprintf(label, sizeof(label), "Unblock all (%zu blocked)", core.BlockedCount());
				if (ImGuiMCP::Button(label)) {
					core.ClearBlocked();
				}
			}

			if (changed) {
				s.Save();
			}
		}

		// ---- custom killmoves per weapon keyword
		int  g_cat = 0;
		char g_newKeyword[64] = "";
		int  g_filter = -1;  // source filter, -1 = all

		void __stdcall RenderCustom()
		{
			auto& s = Settings::Get();
			auto& core = Core::Get();
			ImGuiMCP::TextWrapped(
				"Pick the killmoves used for a weapon keyword. A keyword with nothing ticked uses every fitting killmove. "
				"Ticked ones are played with that weapon even if made for another one. Creatures always use creature killmoves.");

			std::vector<std::string> cats = { "WeapTypeSword", "WeapTypeGreatsword", "WeapTypeWarAxe", "WeapTypeBattleaxe", "WeapTypeMace",
				"WeapTypeWarhammer", "WeapTypeDagger", "Unarmed" };
			for (auto& [cat, set] : s.custom) {
				if (std::find(cats.begin(), cats.end(), cat) == cats.end()) {
					cats.push_back(cat);
				}
			}
			auto current = core.WeaponCategory();
			ImGuiMCP::Text("Your weapon now: %s", current.c_str());
			g_cat = std::clamp(g_cat, 0, static_cast<int>(cats.size()) - 1);
			if (ImGuiMCP::BeginCombo("Weapon keyword", cats[g_cat].c_str())) {
				for (int i = 0; i < static_cast<int>(cats.size()); ++i) {
					auto it = s.custom.find(cats[i]);
					std::string label = cats[i] + (it != s.custom.end() && !it->second.empty() ? std::format("  ({} chosen)", it->second.size()) : "");
					if (ImGuiMCP::Selectable(label.c_str(), i == g_cat)) {
						g_cat = i;
					}
				}
				ImGuiMCP::EndCombo();
			}
			ImGuiMCP::InputText("##kw", g_newKeyword, sizeof(g_newKeyword));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button("Add keyword") && g_newKeyword[0]) {
				s.custom[g_newKeyword];
				g_newKeyword[0] = 0;
			}
			auto& set = s.custom[cats[g_cat]];
			bool  changed = false;
			if (ImGuiMCP::Button("Clear this keyword (= automatic)")) {
				set.clear();
				changed = true;
			}
			ImGuiMCP::SameLine();
			const char* filters[] = { "All", "Vanilla & others", "Low-blow", "Thicc Thighs" };
			int         f = g_filter + 1;
			ImGuiMCP::SetNextItemWidth(180.0f);
			if (ImGuiMCP::Combo("Show", &f, filters, 4)) {
				g_filter = f - 1;
			}

			ImGuiMCP::BeginChild("anims", ImGuiMCP::ImVec2{ 0.0f, 420.0f }, 1);
			int id = 0;
			for (auto& a : core.Animations()) {
				if (a.creature || (g_filter >= 0 && a.source != g_filter)) {
					continue;
				}
				ImGuiMCP::PushID(id++);
				bool on = set.contains(a.event);
				if (ImGuiMCP::Checkbox("##on", &on)) {
					if (on) {
						set.insert(a.event);
					} else {
						set.erase(a.event);
					}
					changed = true;
				}
				ImGuiMCP::SameLine();
				if (ImGuiMCP::SmallButton("Test")) {
					core.Test(a.event);
				}
				ImGuiMCP::SameLine();
				ImGuiMCP::Text("[%s] %s  (%zu)", SourceName(a.source), a.event.c_str(), a.records.size());
				ImGuiMCP::PopID();
			}
			ImGuiMCP::EndChild();
			if (changed) {
				s.SaveCustom();
			}
		}
	}

	void Register()
	{
		if (!SKSEMenuFramework::IsInstalled()) {
			logger::warn("SKSE Menu Framework not found: no settings page and no marker");
			return;
		}
		SKSEMenuFramework::SetSection("Zan");
		SKSEMenuFramework::AddSectionItem("Settings", RenderSettings);
		SKSEMenuFramework::AddSectionItem("Custom killmoves", RenderCustom);
		SKSEMenuFramework::AddHudElement(DrawMarkers);
	}
}
