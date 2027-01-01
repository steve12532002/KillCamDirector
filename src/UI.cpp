#include "PCH.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>

#include "SKSEMenuFramework.h"

#include <SimpleIni.h>
#include <fstream>
#include <map>

#include "Director.h"
#include "Settings.h"
#include "UI.h"

namespace KCD::UI
{
	namespace
	{
		void __stdcall DrawLetterbox()
		{
			float lb = Director::Get().CurrentLetterbox();
			if (lb <= 0.001f) {
				return;
			}
			auto io = ImGuiMCP::GetIO();
			if (!io) {
				return;
			}
			float w = io->DisplaySize.x;
			float h = io->DisplaySize.y;
			float bar = h * lb;
			auto  dl = ImGuiMCP::GetBackgroundDrawList();
			ImGuiMCP::ImDrawListManager::AddRectFilled(dl, ImGuiMCP::ImVec2{ 0, 0 }, ImGuiMCP::ImVec2{ w, bar }, IM_COL32(0, 0, 0, 255), 0.0f, 0);
			ImGuiMCP::ImDrawListManager::AddRectFilled(dl, ImGuiMCP::ImVec2{ 0, h - bar }, ImGuiMCP::ImVec2{ w, h }, IM_COL32(0, 0, 0, 255), 0.0f, 0);
		}

		// A title picture (Titles/*.png, blood-dripping letters): loaded once, drawn centred, slamming in.
		struct TitleTex
		{
			ImGuiMCP::ImTextureID id{ 0 };
			float                 w{ 0 }, h{ 0 };
			bool                  tried{ false };
			int                   cols{ 1 }, rows{ 1 }, frames{ 1 };
			float                 fps{ 16.0f };
		};
		float g_titleTime = 0.0f;  // seconds the title has been on screen

		bool DrawTitleImage(const char* a_file, float a_w, float a_h, float a_alpha, float a_size)
		{
			static std::map<std::string, TitleTex> cache;
			auto& t = cache[a_file];
			if (!t.tried) {
				t.tried = true;
				std::string path = std::string("Data\\SKSE\\Plugins\\KillCamDirector\\Titles\\") + a_file;
				// the picture's size from its PNG header
				std::ifstream in(path, std::ios::binary);
				unsigned char hdr[24]{};
				if (in.read(reinterpret_cast<char*>(hdr), 24)) {
					t.w = static_cast<float>((hdr[16] << 24) | (hdr[17] << 16) | (hdr[18] << 8) | hdr[19]);
					t.h = static_cast<float>((hdr[20] << 24) | (hdr[21] << 16) | (hdr[22] << 8) | hdr[23]);
				}
				ImGuiMCP::ImVec2 size{ 0, 0 };
				static auto load = SKSEMenuFramework::Model::Internal::GetFunction<SKSEMenuFramework::Model::LoadTextureFuction>("LoadTexture");
				t.id = load ? load(path.c_str(), &size) : 0;
				if (size.x > 0 && size.y > 0) {
					t.w = size.x;
					t.h = size.y;
				}
				CSimpleIniA sheet;
				sheet.SetUnicode();
				if (sheet.LoadFile("Data\\SKSE\\Plugins\\KillCamDirector\\Titles\\Titles.ini") >= 0) {
					t.cols = std::max(1, static_cast<int>(sheet.GetLongValue(a_file, "Columns", 1)));
					t.rows = std::max(1, static_cast<int>(sheet.GetLongValue(a_file, "Rows", 1)));
					t.frames = std::clamp(static_cast<int>(sheet.GetLongValue(a_file, "Frames", t.cols * t.rows)), 1, t.cols * t.rows);
					t.fps = std::max(1.0f, static_cast<float>(sheet.GetDoubleValue(a_file, "FPS", 16.0)));
				}
				logger::info("Title picture {}: {} ({:.0f} x {:.0f}, {} frames)", path, t.id ? "loaded" : "COULD NOT BE LOADED - using text", t.w, t.h, t.frames);
			}
			if (!t.id || t.w <= 0 || t.h <= 0) {
				return false;
			}
			float cw = t.w / t.cols, ch = t.h / t.rows;  // one frame of the sheet
			int   f = std::min(t.frames - 1, static_cast<int>(g_titleTime * t.fps));
			float u0 = static_cast<float>(f % t.cols) / t.cols, v0 = static_cast<float>(f / t.cols) / t.rows;
			float u1 = u0 + 1.0f / t.cols, v1 = v0 + 1.0f / t.rows;
			float aspect = cw / ch;
			// wide titles fill ~60% of the width, square ones ~55% of the height
			float dh = aspect > 1.5f ? std::min(a_w * 0.62f / aspect, a_h * 0.36f) : a_h * 0.42f;
			dh *= a_size * (1.0f + 0.5f * (1.0f - a_alpha) * (1.0f - a_alpha));
			float dw = dh * aspect;
			// in the lower part of the screen: the last shot is a close-up of the player's face
			float cx = a_w * 0.5f, cy = a_h * 0.94f - dh * 0.5f / (1.0f + 0.5f * (1.0f - a_alpha) * (1.0f - a_alpha));
			auto  dl = ImGuiMCP::GetForegroundDrawList();
			ImGuiMCP::ImDrawListManager::AddImage(dl, t.id, ImGuiMCP::ImVec2{ cx - dw * 0.5f, cy - dh * 0.5f }, ImGuiMCP::ImVec2{ cx + dw * 0.5f, cy + dh * 0.5f },
				ImGuiMCP::ImVec2{ u0, v0 }, ImGuiMCP::ImVec2{ u1, v1 }, IM_COL32(255, 255, 255, static_cast<int>(255 * a_alpha)));
			return true;
		}

		// dark screen edges and the final title (FATALITY...)
		void __stdcall DrawOverlay()
		{
			auto io = ImGuiMCP::GetIO();
			if (!io) {
				return;
			}
			float w = io->DisplaySize.x;
			float h = io->DisplaySize.y;
			auto& d = Director::Get();
			if (float dk = d.CurrentDarken(); dk > 0.01f) {
				auto  dl = ImGuiMCP::GetBackgroundDrawList();
				auto  edge = IM_COL32(0, 0, 0, static_cast<int>(235 * dk));
				auto  none = IM_COL32(0, 0, 0, 0);
				float bx = w * 0.30f, by = h * 0.30f;
				namespace M = ImGuiMCP::ImDrawListManager;
				M::AddRectFilledMultiColor(dl, ImGuiMCP::ImVec2{ 0, 0 }, ImGuiMCP::ImVec2{ bx, h }, edge, none, none, edge);
				M::AddRectFilledMultiColor(dl, ImGuiMCP::ImVec2{ w - bx, 0 }, ImGuiMCP::ImVec2{ w, h }, none, edge, edge, none);
				M::AddRectFilledMultiColor(dl, ImGuiMCP::ImVec2{ 0, 0 }, ImGuiMCP::ImVec2{ w, by }, edge, edge, none, none);
				M::AddRectFilledMultiColor(dl, ImGuiMCP::ImVec2{ 0, h - by }, ImGuiMCP::ImVec2{ w, h }, none, none, edge, edge);
			}
			auto [text, rgb, alpha] = d.CurrentTitle();
			g_titleTime = (text && alpha > 0.0f) ? g_titleTime + std::clamp(io->DeltaTime, 0.0f, 0.1f) : 0.0f;
			auto& st = Settings::Get();
			if (text && *text && alpha > 0.0f && st.titleStyle == 0) {
				return;
			}
			if (text && *text && alpha > 0.0f && (st.titleStyle == 1 || st.titleStyle == 2)) {
				if (DrawTitleImage(st.titleStyle == 1 ? "Fatality.png" : "Zan.png", w, h, alpha, st.titleSize)) {
					return;
				}
			}
			if (text && *text && alpha > 0.0f) {
				auto  dl = ImGuiMCP::GetForegroundDrawList();
				auto  font = ImGuiMCP::GetFont();
				float size = h * 0.13f * st.titleSize;
				auto  ts = ImGuiMCP::ImFontManger::CalcTextSizeA(font, size, 1e9f, 0.0f, text, nullptr, nullptr);
				// slams in: starts larger, settles
				float scale = 1.0f + 0.6f * (1.0f - alpha) * (1.0f - alpha);
				size *= scale;
				ts.x *= scale;
				ts.y *= scale;
				float x = (w - ts.x) * 0.5f, y = h * 0.80f - ts.y * 0.5f;
				int   r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
				int   a = static_cast<int>(255 * alpha);
				namespace M = ImGuiMCP::ImDrawListManager;
				// dark outline, then the letters
				for (int ox = -3; ox <= 3; ox += 3) {
					for (int oy = -3; oy <= 3; oy += 3) {
						if (ox || oy) {
							M::AddText(dl, font, size, ImGuiMCP::ImVec2{ x + ox * scale, y + oy * scale }, IM_COL32(0, 0, 0, a), text, nullptr, 0.0f, nullptr);
						}
					}
				}
				M::AddText(dl, font, size, ImGuiMCP::ImVec2{ x, y }, IM_COL32(r, g, b, a), text, nullptr, 0.0f, nullptr);
			}
		}

		void __stdcall RenderSettings()
		{
			auto& s = Settings::Get();
			bool  changed = false;

			changed |= ImGuiMCP::Checkbox("Enabled", &s.enabled);
			changed |= ImGuiMCP::Checkbox("Hide the HUD and other on-screen menus during the killmove", &s.hideUI);
			changed |= ImGuiMCP::Checkbox("Paired animations that are not killmoves: film only Zan's executions (not grabs)", &s.zanPairsOnly);

			// preset picker
			std::vector<std::string> names{ "Random" };
			for (auto& p : s.presets) {
				names.push_back(p.name);
			}
			int current = 0;
			for (int i = 0; i < static_cast<int>(names.size()); ++i) {
				if (_stricmp(names[i].c_str(), s.preset.c_str()) == 0) {
					current = i;
				}
			}
			std::vector<const char*> items;
			for (auto& n : names) {
				items.push_back(n.c_str());
			}
			if (ImGuiMCP::Combo("Preset", &current, items.data(), static_cast<int>(items.size()))) {
				s.preset = names[current];
				changed = true;
			}

			ImGuiMCP::SeparatorText("Framing");
			changed |= ImGuiMCP::SliderFloat("Camera distance", &s.distanceScale, 0.5f, 1.5f, "%.2fx");
			changed |= ImGuiMCP::Checkbox("Auto zoom (closer when the fighters are close)", &s.autoZoom);
			changed |= ImGuiMCP::Checkbox("Prefer the side that shows your face", &s.preferFace);
			changed |= ImGuiMCP::Checkbox("Avoid walls", &s.collision);
			if (s.collision) {
				changed |= ImGuiMCP::Checkbox("Indoors: one calm shot from the open side of the room", &s.interiorStatic);
			}

			ImGuiMCP::SeparatorText("Letterbox");
			bool lbOverride = s.letterboxOverride >= 0.0f;
			if (ImGuiMCP::Checkbox("Override preset letterbox", &lbOverride)) {
				s.letterboxOverride = lbOverride ? 0.10f : -1.0f;
				changed = true;
			}
			if (lbOverride) {
				float pct = s.letterboxOverride * 100.0f;
				if (ImGuiMCP::SliderFloat("Bar height (% of screen)", &pct, 0.0f, 20.0f, "%.0f%%")) {
					s.letterboxOverride = pct / 100.0f;
					changed = true;
				}
			}

			ImGuiMCP::SeparatorText("Slow motion (all presets)");
			const char* slowItems[] = { "Off", "On each hit / kill (finisher)", "Whole killmove" };
			int         slowIdx = std::clamp(s.slowMode, 0, 2);
			if (ImGuiMCP::Combo("Slow motion", &slowIdx, slowItems, 3)) {
				s.slowMode = slowIdx;
				changed = true;
			}
			if (s.slowMode > 0) {
				changed |= ImGuiMCP::SliderFloat("Game speed while slow", &s.slowScale, 0.1f, 0.9f, "%.2fx");
			}
			if (s.slowMode == 1) {
				changed |= ImGuiMCP::SliderFloat("Seconds per hit", &s.slowDuration, 0.2f, 2.5f, "%.1f s");
			}

			ImGuiMCP::SeparatorText("Title (presets with a title, e.g. Fatality)");
			const char* titleItems[] = { "Off", "FATALITY (blood)", "\xE6\x96\xAC (blood)", "Plain text" };
			int         titleIdx = std::clamp(s.titleStyle, 0, 3);
			if (ImGuiMCP::Combo("Title", &titleIdx, titleItems, 4)) {
				s.titleStyle = titleIdx;
				changed = true;
			}
			changed |= ImGuiMCP::SliderFloat("Title size", &s.titleSize, 0.4f, 1.8f, "%.2fx");

			ImGuiMCP::SeparatorText("Presets");
			if (ImGuiMCP::Button("Reload presets from disk")) {
				s.LoadPresets();
			}
			ImGuiMCP::Text("%d presets loaded", static_cast<int>(s.presets.size()));
			if (auto p = Director::Get().CurrentPreset(); p && Director::Get().IsActive()) {
				ImGuiMCP::Text("Now filming with: %s", p->name.c_str());
			}

			if (changed) {
				s.SaveUser();
			}
		}
	}

	void Register()
	{
		if (!SKSEMenuFramework::IsInstalled()) {
			logger::warn("SKSE Menu Framework not found: no settings page and no letterbox bars");
			return;
		}
		SKSEMenuFramework::SetSection("KillCam Director");
		SKSEMenuFramework::AddSectionItem("Settings", RenderSettings);
		SKSEMenuFramework::AddHudElement(DrawOverlay);
		SKSEMenuFramework::AddHudElement(DrawLetterbox);
		logger::info("SKSE Menu Framework page registered");
	}
}
