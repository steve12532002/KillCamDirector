#include "PCH.h"
#include "Director.h"

#include <windows.h>

#include <set>

#include <MinHook.h>

namespace KCD
{
	namespace
	{
		using Vec = RE::NiPoint3;

		constexpr float kPi = 3.14159265358979f;

		float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
		float Lerp(float a, float b, float t) { return a + (b - a) * t; }
		float Smooth(float t)
		{
			t = Clamp01(t);
			return t * t * (3 - 2 * t);
		}
		float Damp(float a_dt, float a_tau) { return a_tau <= 0.0001f ? 1.0f : 1.0f - std::exp(-a_dt / a_tau); }

		Vec Normalized(Vec v, Vec a_fallback)
		{
			float l = v.Length();
			return l > 1e-4f ? v / l : a_fallback;
		}

		Vec RotZ(const Vec& v, float a)
		{
			float c = std::cos(a), s = std::sin(a);
			return { v.x * c - v.y * s, v.x * s + v.y * c, v.z };
		}

		Vec Column(const RE::NiMatrix3& m, int c) { return { m.entry[0][c], m.entry[1][c], m.entry[2][c] }; }

		Vec Focus(RE::Actor* a_actor)
		{
			static const RE::BSFixedString names[] = { RE::BSFixedString("NPC Spine2 [Spn2]"), RE::BSFixedString("NPC Spine1 [Spn1]"), RE::BSFixedString("NPC COM [COM ]") };
			if (auto root = a_actor->Get3D(false)) {
				for (auto& n : names) {
					if (auto node = root->GetObjectByName(n)) {
						return node->world.translate;
					}
				}
			}
			auto p = a_actor->GetPosition();
			p.z += 90.0f;
			return p;
		}

		bool IsSynced(RE::Actor* a_actor)
		{
			static const RE::BSFixedString kSynced("bIsSynced");
			bool v = false;
			return a_actor && a_actor->GetGraphVariableBool(kSynced, v) && v;
		}

		// Direction the actor's upper body faces, from the shoulder line (works even when the
		// animation turns the body away from the actor's own heading).
		std::optional<Vec> BodyFacing(RE::Actor* a_actor)
		{
			static const RE::BSFixedString kL("NPC L UpperArm [LUar]");
			static const RE::BSFixedString kR("NPC R UpperArm [RUar]");
			auto root = a_actor->Get3D(false);
			if (!root) {
				return std::nullopt;
			}
			auto l = root->GetObjectByName(kL);
			auto r = root->GetObjectByName(kR);
			if (!l || !r) {
				return std::nullopt;
			}
			Vec right = r->world.translate - l->world.translate;
			right.z = 0;
			if (right.Length() < 1.0f) {
				return std::nullopt;
			}
			Vec fwd{ -right.y, right.x, 0 };  // up x right
			return Normalized(fwd, { 0, 1, 0 });
		}

		// Only world geometry blocks the camera - actors, ragdolls, weapons, clutter, triggers etc. do not.
		bool IsSolidLayer(RE::COL_LAYER a_layer)
		{
			switch (a_layer) {
			case RE::COL_LAYER::kStatic:
			case RE::COL_LAYER::kAnimStatic:
			case RE::COL_LAYER::kTrees:
			case RE::COL_LAYER::kTerrain:
			case RE::COL_LAYER::kGround:
			case RE::COL_LAYER::kProps:
				return true;
			default:
				return false;
			}
		}

		// Fraction (0..1) of the segment a->b that is free of world geometry. Non-solid hits
		// (the fighters themselves, clutter...) are skipped by re-casting from just past them.
		float FreeFraction(RE::Actor* a_ref, const Vec& a_from, const Vec& a_to, int a_layer)
		{
			auto cell = a_ref ? a_ref->GetParentCell() : nullptr;
			auto world = cell ? cell->GetbhkWorld() : nullptr;
			if (!world) {
				return 1.0f;
			}
			const float scale = RE::bhkWorld::GetWorldScale();
			const Vec   seg = a_to - a_from;
			const float len = seg.Length();
			if (len < 1.0f) {
				return 1.0f;
			}
			float start = 0.0f;  // fraction along the segment already cleared
			for (int i = 0; i < 8 && start < 1.0f; ++i) {
				RE::bhkPickData pick;
				Vec             from = a_from + seg * start;
				pick.rayInput.from = RE::hkVector4(from * scale);
				pick.rayInput.to = RE::hkVector4(a_to * scale);
				pick.rayInput.filterInfo.SetCollisionLayer(static_cast<RE::COL_LAYER>(a_layer));
				{
					RE::BSReadLockGuard lock(world->worldLock);
					world->PickObject(pick);
				}
				if (!pick.rayOutput.HasHit()) {
					return 1.0f;
				}
				float hit = start + (1.0f - start) * std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f);
				auto  col = pick.rayOutput.rootCollidable;
				if (col && IsSolidLayer(col->GetCollisionLayer())) {
					return hit;
				}
				start = hit + 5.0f / len;  // step just past the non-solid object
			}
			return 1.0f;
		}

		void Notify(const char* a_msg)
		{
			using func_t = void (*)(const char*, const char*, bool);
			static REL::Relocation<func_t> func{ RELOCATION_ID(52050, 52933) };
			func(a_msg, nullptr, true);
		}

		// ---------------------------------------------------------------- anim events
		class AnimSink : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
		{
		public:
			static AnimSink* Get()
			{
				static AnimSink s;
				return &s;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* a_event, RE::BSTEventSource<RE::BSAnimationGraphEvent>*) override
			{
				if (a_event && a_event->tag.c_str()) {
					Director::Get().OnAnimEvent(a_event->tag.c_str());
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// ---------------------------------------------------------------- camera hook
		using UpdateFn = void (*)(RE::PlayerCamera*);
		UpdateFn g_origUpdate = nullptr;

		void HookedUpdate(RE::PlayerCamera* a_this)
		{
			g_origUpdate(a_this);
			Director::Get().OnCameraUpdate(a_this);
		}
	}

	void Director::InstallHooks()
	{
		REL::Relocation<std::uintptr_t> target{ RELOCATION_ID(49852, 50784) };
		if (MH_Initialize() != MH_OK) {
			logger::error("MinHook init failed");
			return;
		}
		auto addr = reinterpret_cast<LPVOID>(target.address());
		if (MH_CreateHook(addr, reinterpret_cast<LPVOID>(&HookedUpdate), reinterpret_cast<LPVOID*>(&g_origUpdate)) != MH_OK ||
			MH_EnableHook(addr) != MH_OK) {
			logger::error("Failed to hook PlayerCamera::Update");
			return;
		}
		logger::info("Hooked PlayerCamera::Update at {:X}", target.address());
	}

	void Director::OnAnimEvent(std::string_view a_tag)
	{
		if (!_active) {
			return;
		}
		std::string t{ a_tag };
		std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (t.find("hitframe") != std::string::npos || t.find("killactor") != std::string::npos ||
			t.find("decapitate") != std::string::npos) {
			_hitTriggers.fetch_add(1);
			_cutTriggers.fetch_add(1);
			if (Settings::Get().verbose) {
				logger::info("anim event {}", a_tag);
			}
		}
	}

	RE::Actor* Director::FindPartner(RE::PlayerCharacter* a_player) const
	{
		RE::Actor* best = nullptr;
		float      maxD = Settings::Get().maxPartnerDistance;
		float      bestD = maxD * maxD;
		auto       pos = a_player->GetPosition();
		if (auto lists = RE::ProcessLists::GetSingleton()) {
			lists->ForEachHighActor([&](RE::Actor* a) {
				if (a && a != a_player && (a->IsInKillMove() || IsSynced(a))) {
					float d = a->GetPosition().GetSquaredDistance(pos);
					if (d < bestD) {
						bestD = d;
						best = a;
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		return best;
	}

	bool Director::WantsCamera(RE::PlayerCharacter* a_player) const
	{
		if (a_player->IsInKillMove()) {
			return true;
		}
		if (!IsSynced(a_player)) {
			return false;
		}
		// Paired animations without the killmove flag also come from grabs and throws (Grapple...). With Zan
		// installed, its executions are the only ones of those that get filmed.
		if (Settings::Get().zanPairsOnly) {
			using Fn = bool (*)();
			static Fn zan = [] {
				auto mod = GetModuleHandleW(L"Zan.dll");
				return mod ? reinterpret_cast<Fn>(GetProcAddress(mod, "Zan_IsExecuting")) : nullptr;
			}();
			if (zan && !zan()) {
				static bool s_loggedGrab = false;
				if (!s_loggedGrab) {
					logger::info("Paired animation that is not a killmove nor a Zan execution (a grab?) - not filming");
					s_loggedGrab = true;
				}
				return false;
			}
		}
		// paired animation (e.g. modded or sneak killmoves that never set the killmove flag):
		// only film it when the other actor is an enemy / dying, not hugs or feeding scenes
		auto        partner = FindPartner(a_player);
		static bool s_logged = false;
		if (!partner) {
			if (!s_logged) {
				logger::info("Player is in a paired animation but no partner was found nearby - not filming");
				s_logged = true;
			}
			return false;
		}
		s_logged = false;
		bool ok = partner->IsInKillMove() || partner->IsDead() || partner->IsHostileToActor(a_player) || a_player->IsInCombat();
		static bool s_loggedNo = false;
		if (!ok && !s_loggedNo) {
			logger::info("Paired animation with {} is not a fight - not filming", partner->GetDisplayFullName());
		}
		s_loggedNo = !ok;
		return ok;
	}

	void Director::SetTimeMultiplier(float a_mult)
	{
		if (auto timer = RE::BSTimer::GetSingleton()) {
			timer->SetGlobalTimeMultiplier(a_mult, true);
		}
		_timeMult = a_mult;
	}

	void Director::OnCameraUpdate(RE::PlayerCamera* a_camera)
	{
		auto player = RE::PlayerCharacter::GetSingleton();
		auto& s = Settings::Get();
		if (!player || !a_camera || !a_camera->cameraRoot) {
			return;
		}
		auto  timer = RE::BSTimer::GetSingleton();
		float dt = timer ? timer->realTimeDelta : (1.0f / 60.0f);
		float gdt = timer ? timer->delta : dt;
		dt = std::clamp(dt, 0.0f, 0.1f);
		gdt = std::clamp(gdt, 0.0f, 0.1f);

		auto ui = RE::UI::GetSingleton();
		if (ui && ui->GameIsPaused()) {
			if (_active) {
				ApplyCamera(a_camera, { _lastPos.x, _lastPos.y, _lastPos.z }, _lastRot);
			}
			return;
		}

		HideUI(_active && s.hideUI);
		LockControls(_active);

		bool want = s.enabled && WantsCamera(player);
		if (want) {
			_offTimer = 0;
			if (!_active) {
				Start(player, a_camera);
			}
		} else if (_active) {
			_offTimer += dt;
			float hold = _preset ? _preset->hold : 0.0f;
			if (hold > 0.0f && !_holding && !_shots.empty()) {
				// the killmove is over: hard cut to the final shot and hold it, title on screen
				_holding = true;
				_shot = _shots.size() - 1;
				_shotTime = 0.0f;
				_snap = true;
				_axisInit = false;
				_titlePreset = _preset;
			}
			if (!s.enabled || _offTimer >= std::max(s.stopDelay, hold)) {
				Stop(a_camera);
				_offTimer = 0;
			}
		}

		if (_active) {
			UpdateActive(player, a_camera, dt, gdt);
			return;
		}

		_sinceStop += dt;
		// hand the camera back smoothly
		if (_outTimer > 0.0f && s.blendOut > 0.0f) {
			auto&  w = a_camera->cameraRoot->world;
			float  t = Smooth(1.0f - _outTimer / s.blendOut);
			Vec    vp = w.translate;
			Vec    lp{ _lastPos.x, _lastPos.y, _lastPos.z };
			Vec    pos = lp + (vp - lp) * t;
			// blend forward vectors, rebuild
			Vec f0 = Column(_lastRot, _fwdCol) * static_cast<float>(_fwdSign);
			Vec f1 = Column(w.rotate, _fwdCol) * static_cast<float>(_fwdSign);
			Vec f = Normalized(f0 + (f1 - f0) * t, f1);
			ApplyCamera(a_camera, { pos.x, pos.y, pos.z }, LookRotation({ f.x, f.y, f.z }));
			_outTimer -= dt;
		} else {
			DetectAxes(player, a_camera);
		}
		UpdateLetterbox(dt, 0.0f);
		{
			float d = _darken.load();
			_darken = d < 0.01f ? 0.0f : d + (0.0f - d) * Damp(dt, 0.2f);
		}
		UpdateSlowMotion(dt);
	}

	// Every on-screen menu that does not pause the game (HUD, compass, widgets, combat-rank and similar mods'
	// overlays made in Flash) is made invisible while the camera films - checked every frame, so one that shows
	// itself again is hidden again - and exactly those are shown again afterwards.
	void Director::HideUI(bool a_hide)
	{
		auto ui = RE::UI::GetSingleton();
		if (!ui) {
			return;
		}
		if (!a_hide) {
			for (auto& name : _hiddenMenus) {
				auto it = ui->menuMap.find(RE::BSFixedString(name));
				if (it != ui->menuMap.end() && it->second.menu && it->second.menu->uiMovie) {
					it->second.menu->uiMovie->SetVisible(true);
				}
			}
			_hiddenMenus.clear();
			return;
		}
		static const std::set<std::string_view> keep{ "Console", "Cursor Menu", "Loading Menu", "Fader Menu", "Main Menu",
			"Mist Menu", "Console Native UI Menu" };
		for (auto& [name, entry] : ui->menuMap) {
			auto& menu = entry.menu;
			if (!menu || !menu->uiMovie || menu->PausesGame() || keep.contains(name.c_str())) {
				continue;
			}
			if (menu->uiMovie->GetVisible()) {
				menu->uiMovie->SetVisible(false);
				if (std::find(_hiddenMenus.begin(), _hiddenMenus.end(), name.c_str()) == _hiddenMenus.end()) {
					_hiddenMenus.emplace_back(name.c_str());
				}
			}
		}
	}

	// The player stays put until the camera (and a title held after the killmove) is done: it could walk, attack
	// and jump away while the last shot and the title were still on screen.
	void Director::LockControls(bool a_lock)
	{
		using F = RE::UserEvents::USER_EVENT_FLAG;
		constexpr auto kLocked = static_cast<std::uint32_t>(F::kMovement) | static_cast<std::uint32_t>(F::kFighting) |
		                         static_cast<std::uint32_t>(F::kJumping) | static_cast<std::uint32_t>(F::kSneaking) |
		                         static_cast<std::uint32_t>(F::kActivate) | static_cast<std::uint32_t>(F::kPOVSwitch) |
		                         static_cast<std::uint32_t>(F::kMainFour);
		auto cm = RE::ControlMap::GetSingleton();
		if (!cm || a_lock == _controlsLocked) {
			return;
		}
		if (a_lock) {
			std::uint32_t enabled = 0, stored = 0;
			cm->GetControlsState(enabled, stored);
			_controlsWere = enabled & kLocked;
			cm->ToggleControls(static_cast<F>(kLocked), false, false);
		} else if (_controlsWere) {
			cm->ToggleControls(static_cast<F>(_controlsWere), true, false);  // only what was on before
		}
		_controlsLocked = a_lock;
	}

	void Director::Start(RE::PlayerCharacter* a_player, RE::PlayerCamera* a_camera)
	{
		auto& s = Settings::Get();
		if (!(_sinceStop < 1.5f && _preset)) {
			_preset = s.PickPreset();
		}
		static Preset fallback = [] {
			Preset p;
			p.name = "Built-in";
			p.shots.push_back(Shot{});
			return p;
		}();
		if (!_preset) {
			_preset = &fallback;
		}
		const bool resume = _sinceStop < 1.5f && _preset != nullptr && !_shots.empty();
		_active = true;
		if (_holding) {
			_holding = false;  // a new killmove during the hold: back to filming
			_titleAlpha = 0.0f;
		}
		_hitTriggers = 0;
		_outTimer = 0;
		if (resume) {
			// the killmove flag dropped for a moment between animation states: keep filming the same take
			a_player->AddAnimationGraphEventSink(AnimSink::Get());
			if (auto partner = _partner.get()) {
				partner->AddAnimationGraphEventSink(AnimSink::Get());
			}
			logger::info("Killmove camera resume ({:.2f}s gap)", _sinceStop);
			return;
		}
		_zoom = 1.0f;
		_tight = false;
		_needFraming = true;
		_pullIn = 1.0f;
		_time = _shotTime = 0;
		_shot = 0;
		_hitTriggers = 0;
		_cutTriggers = 0;
		_kick = 0;
		_slowTimer = 0;
		_shots = _preset->shots;
		if (_preset->shuffle && _shots.size() > 2) {
			std::shuffle(_shots.begin(), _shots.end() - 1, _rng);
		}
		_outTimer = 0;
		_partner.reset();
		if (auto partner = FindPartner(a_player)) {
			_partner = partner->GetHandle();
			partner->AddAnimationGraphEventSink(AnimSink::Get());
		}
		a_player->AddAnimationGraphEventSink(AnimSink::Get());

		_forcedThird = false;
		if (s.forceThirdPerson && a_camera->IsInFirstPerson()) {
			a_camera->ForceThirdPerson();
			_forcedThird = true;
		}
		_savedFOV = a_camera->GetRuntimeData2().worldFOV;

		// start the first shot from wherever the game camera is now
		auto& w = a_camera->cameraRoot->world;
		Vec   f = Column(w.rotate, _fwdCol) * static_cast<float>(_fwdSign);
		_camPos = { w.translate.x, w.translate.y, w.translate.z };
		_camTarget = { w.translate.x + f.x * 150.0f, w.translate.y + f.y * 150.0f, w.translate.z + f.z * 150.0f };

		auto& shot = _shots.front();
		_side = shot.side == 1 ? 1 : shot.side == -1 ? -1 : (std::uniform_int_distribution<int>(0, 1)(_rng) ? 1 : -1);
		_sidePending = shot.side == 0 && shot.anchor == 0 && s.preferFace;
		_snap = shot.blend <= 0.0f;
		_blendLen = _blendTimer = shot.blend;
		_axisInit = false;
		_facingInit = false;
		{
			auto pa = _partner.get();
			logger::info("Killmove camera start: preset '{}', partner {} (killmove flag {}, synced {}, distance {:.0f})",
				_preset->name, pa ? pa->GetDisplayFullName() : "none", a_player->IsInKillMove(), IsSynced(a_player),
				pa ? pa->GetPosition().GetDistance(a_player->GetPosition()) : -1.0f);
		}
	}

	void Director::Stop(RE::PlayerCamera* a_camera)
	{
		auto player = RE::PlayerCharacter::GetSingleton();
		if (player) {
			player->RemoveAnimationGraphEventSink(AnimSink::Get());
		}
		if (auto partner = _partner.get()) {
			partner->RemoveAnimationGraphEventSink(AnimSink::Get());
		}
		_partner.reset();
		if (_savedFOV > 0.0f) {
			a_camera->GetRuntimeData2().worldFOV = _savedFOV;
		}
		_active = false;
		HideUI(false);
		LockControls(false);
		_holding = false;
		_titleAlpha = 0.0f;
		_titlePreset = nullptr;
		_sinceStop = 0.0f;
		_outTimer = Settings::Get().blendOut;
		if (_forcedThird) {
			a_camera->ForceFirstPerson();
			_forcedThird = false;
			_outTimer = 0;
		}
		logger::info("Killmove camera end");
	}

	void Director::UpdateActive(RE::PlayerCharacter* a_player, RE::PlayerCamera* a_camera, float a_dt, float a_gdt)
	{
		auto& s = Settings::Get();
		auto& shots = _shots;

		_time += a_gdt;
		_shotTime += a_gdt;
		// a hit cuts straight to another shot (not to the final one, not twice within half a second)
		if (int cuts = _cutTriggers.exchange(0); cuts > 0 && _preset->cutOnHit && !_holding && shots.size() > 2 && _shotTime > 0.5f) {
			std::size_t next = _shot + 1;
			if (next >= shots.size() - 1) {
				next = std::uniform_int_distribution<std::size_t>(0, shots.size() - 2)(_rng);
				if (next == _shot) {
					next = (next + 1) % (shots.size() - 1);
				}
			}
			_shot = next;
			_shotTime = 0.0f;
			_snap = true;
			_axisInit = false;
			_kick = 1.0f;
			if (!_tight) {
				_needFraming = true;
			}
		}
		if (_holding) {
			_titleAlpha = std::min(1.0f, _titleAlpha.load() + a_dt * 4.0f);
		}
		while (!_holding && _shot + 1 < shots.size() && _shotTime >= shots[_shot].duration) {
			_shotTime -= shots[_shot].duration;
			++_shot;
			auto& ns = shots[_shot];
			if (ns.side == 1 || ns.side == -1) {
				_side = ns.side;
			} else if (ns.side == 0) {
				_side = std::uniform_int_distribution<int>(0, 1)(_rng) ? 1 : -1;
				_sidePending = ns.anchor == 0 && s.preferFace;
			}
			_snap = ns.blend <= 0.0f;
			_blendLen = _blendTimer = ns.blend;
			_axisInit = false;
			if (!_tight) {
				_needFraming = true;  // once a take is in tight mode it stays there - no jumping around
			}
		}
		auto& shot = shots[_shot];

		// late partner pick-up (the victim's flag can lag a frame)
		RE::NiPointer<RE::Actor> partner = _partner.get();
		if (!partner && _time < 1.0f) {
			if (auto p = FindPartner(a_player)) {
				_partner = p->GetHandle();
				p->AddAnimationGraphEventSink(AnimSink::Get());
				partner = _partner.get();
			}
		}

		Vec P = Focus(a_player);
		float heading = a_player->GetAngleZ();
		Vec   fwd{ std::sin(heading), std::cos(heading), 0 };
		Vec   O = partner ? Focus(partner.get()) : P + fwd * 120.0f;

		Vec rawAxis = Normalized({ O.x - P.x, O.y - P.y, 0 }, fwd);
		Vec axis{ _axis.x, _axis.y, 0 };
		if (!_axisInit) {
			axis = rawAxis;
			_axisInit = true;
		} else if (axis.Dot(rawAxis) > -0.3f) {
			axis = Normalized(axis + (rawAxis - axis) * Damp(a_dt, 2.5f), rawAxis);
		}
		_axis = { axis.x, axis.y, 0 };

		if (auto bf = BodyFacing(a_player)) {
			Vec cur{ _facing.x, _facing.y, 0 };
			if (!_facingInit) {
				cur = *bf;
				_facingInit = true;
			} else if (cur.Dot(*bf) > -0.5f) {
				cur = Normalized(cur + (*bf - cur) * Damp(a_dt, 0.9f), *bf);
			}
			_facing = { cur.x, cur.y, 0 };
		} else if (!_facingInit) {
			_facing = { fwd.x, fwd.y, 0 };
			_facingInit = true;
		}

		if (_sidePending) {
			// pick the side whose camera ends up more in front of the player's face
			float midYaw = 0.5f * (shot.yaw0 + shot.yaw1) * kPi / 180.0f;
			Vec   face{ _facing.x, _facing.y, 0 };
			float right = RotZ(axis * -1.0f, midYaw).Dot(face);
			float left = RotZ(axis * -1.0f, -midYaw).Dot(face);
			_side = right >= left ? 1 : -1;
			_sidePending = false;
		}

		float sep = Vec{ O.x - P.x, O.y - P.y, 0 }.Length();
		float zoomWant = s.autoZoom ? std::clamp((sep + 70.0f) / 150.0f, 0.6f, 1.35f) : 1.0f;
		_zoom = _zoom + (zoomWant - _zoom) * Damp(a_dt, 1.0f);

		float t = shot.duration > 0 ? Smooth(_shotTime / shot.duration) : 1.0f;
		float yaw = Lerp(shot.yaw0, shot.yaw1, t) * kPi / 180.0f * static_cast<float>(_side);
		float dist = Lerp(shot.dist0, shot.dist1, t) * _zoom * std::max(0.3f, s.distanceScale);
		float height = Lerp(shot.height0, shot.height1, t);
		float fov = Lerp(shot.fov0, shot.fov1, t);

		Vec mid = (P + O) * 0.5f;
		Vec base = axis;
		if (shot.anchor == 1) {
			base = { _facing.x, _facing.y, 0 };
			mid = P + (O - P) * 0.25f;
		}
		Vec dir = RotZ(base * -1.0f, yaw);
		Vec wantPos = mid + dir * dist + Vec{ 0, 0, height };
		Vec wantTarget = P + (O - P) * Clamp01(shot.lookAt);
		float ground = a_player->GetPositionZ();
		if (partner) {
			ground = std::min(ground, partner->GetPositionZ());
		}
		wantPos.z = std::max(wantPos.z, ground + s.minHeight);
		wantTarget.z = std::max(wantTarget.z, ground + 20.0f);

		// ---- tight spaces: pick the most open side once per shot and hold a calm shot from there
		Vec pivot = wantTarget;
		bool interior = false;
		if (auto cell = a_player->GetParentCell()) {
			interior = cell->IsInteriorCell();
		}
		if (s.collision && _needFraming) {
			_needFraming = false;
			Vec   desiredOff = wantPos - pivot;
			float desiredLen = desiredOff.Length();
			Vec   desiredDir = Normalized({ desiredOff.x, desiredOff.y, 0 }, { 0, -1, 0 });
			float freeDesired = FreeFraction(a_player, pivot, wantPos, s.collisionLayer) * desiredLen;
			// probe 16 directions around the pair
			const float probe = std::max(desiredLen, 260.0f);
			float       frees[16];
			float       bestScore = -1e9f;
			Vec         bestDir = desiredDir;
			float       bestFree = freeDesired;
			for (int i = 0; i < 16; ++i) {
				float a = i * (2.0f * kPi / 16.0f);
				Vec   d = RotZ(desiredDir, a);
				Vec   end = pivot + d * probe + Vec{ 0, 0, 25.0f };
				float freeLen = FreeFraction(a_player, pivot, end, s.collisionLayer) * probe;
				frees[i] = freeLen;
				float turn = std::min(a, 2.0f * kPi - a);
				float score = freeLen - turn * 25.0f;
				if (score > bestScore) {
					bestScore = score;
					bestDir = d;
					bestFree = freeLen;
				}
			}
			float sorted[16];
			std::copy(std::begin(frees), std::end(frees), std::begin(sorted));
			std::sort(std::begin(sorted), std::end(sorted));
			float median = sorted[8];
			bool  cramped = interior && s.interiorStatic && median < 220.0f;
			_tight = cramped || freeDesired < desiredLen * 0.75f;
			if (_tight) {
				_tightDir = { bestDir.x, bestDir.y, 0 };
				_tightDist = std::clamp(bestFree * 0.8f, 80.0f, desiredLen);
				logger::info("Tight space ({}): median room size {:.0f}, open side {:.0f}, camera at {:.0f}",
					cramped ? "cramped room" : "preset angle blocked", median, bestFree, _tightDist);
			} else if (s.verbose) {
				logger::info("Room is open (median {:.0f}) - using the preset shot", median);
			}
		}
		if (s.collision && _tight) {
			// small, slow drift so the shot still breathes
			float drift = Lerp(-8.0f, 8.0f, t) * kPi / 180.0f * static_cast<float>(_side);
			Vec   d = RotZ({ _tightDir.x, _tightDir.y, 0 }, drift);
			wantPos = mid + d * _tightDist + Vec{ 0, 0, std::clamp(height, 20.0f, 50.0f) };
		}
		if (s.collision) {
			// pull in smoothly in front of anything still in the way (fast in, slow out)
			Vec   off = wantPos - pivot;
			float len = off.Length();
			float keep = 1.0f;
			if (len > 1.0f) {
				float f = FreeFraction(a_player, pivot, wantPos, s.collisionLayer);
				if (f < 1.0f) {
					keep = std::max(0.25f, (f * len - s.collisionMargin) / len);
				}
			}
			_pullIn = _pullIn + (keep - _pullIn) * Damp(a_dt, keep < _pullIn ? 0.08f : 0.6f);
			wantPos = pivot + off * _pullIn;
		}

		Vec curPos{ _camPos.x, _camPos.y, _camPos.z };
		Vec curTarget{ _camTarget.x, _camTarget.y, _camTarget.z };
		if (_snap) {
			curPos = wantPos;
			curTarget = wantTarget;
			_snap = false;
		} else {
			float tau = s.smoothing;
			if (_blendTimer > 0.0f) {
				tau = std::max(tau, _blendLen * 0.35f);
				_blendTimer -= a_dt;
			}
			float k = Damp(a_dt, tau);
			curPos = curPos + (wantPos - curPos) * k;
			curTarget = curTarget + (wantTarget - curTarget) * Damp(a_dt, tau * 0.7f);
		}
		curPos.z = std::max(curPos.z, ground + s.minHeight * 0.8f);
		_camPos = { curPos.x, curPos.y, curPos.z };
		_camTarget = { curTarget.x, curTarget.y, curTarget.z };

		Vec f = Normalized(curTarget - curPos, fwd);
		auto rot = LookRotation({ f.x, f.y, f.z });
		Vec3 shown = _camPos;
		if (float amp = _preset->shake * (1.0f + 3.0f * _kick); amp > 0.0f) {
			// handheld: a few slow sines, plus a jolt right after a hit cut
			float tt = _time;
			shown.x += amp * (std::sin(tt * 2.3f) * 0.6f + std::sin(tt * 7.1f) * 0.4f * _kick + std::sin(tt * 0.9f) * 0.4f);
			shown.y += amp * (std::sin(tt * 1.7f + 1.3f) * 0.6f + std::sin(tt * 8.3f) * 0.4f * _kick);
			shown.z += amp * (std::sin(tt * 2.9f + 0.7f) * 0.5f + std::sin(tt * 9.7f) * 0.5f * _kick);
		}
		_kick = std::max(0.0f, _kick - a_dt * 3.0f);
		ApplyCamera(a_camera, shown, rot);
		_lastPos = _camPos;
		_lastRot = rot;

		if (fov > 1.0f) {
			a_camera->GetRuntimeData2().worldFOV = fov;
		}

		float lb = s.letterboxOverride >= 0.0f ? s.letterboxOverride : _preset->letterbox;
		UpdateLetterbox(a_dt, lb);
		{
			float d = _darken.load();
			_darken = d + (_preset->darken - d) * Damp(a_dt, 0.2f);
		}
		UpdateSlowMotion(a_dt);
	}

	void Director::UpdateSlowMotion(float a_dt)
	{
		auto& s = Settings::Get();
		bool  want = false;
		int   trig = _hitTriggers.exchange(0);
		if (_active && s.slowMode > 0) {
			if (s.slowMode == 2) {
				want = true;
			} else {
				if (trig > 0) {
					_slowTimer = s.slowDuration;
				}
				if (_slowTimer > 0.0f) {
					want = true;
					_slowTimer -= a_dt;
				}
			}
		}
		float target = want ? std::clamp(s.slowScale, 0.05f, 1.0f) : 1.0f;
		if (!_ownsTimeMult && target == 1.0f) {
			return;
		}
		float m = _timeMult + (target - _timeMult) * Damp(a_dt, 0.08f);
		if (std::abs(m - target) < 0.01f) {
			m = target;
		}
		SetTimeMultiplier(m);
		_ownsTimeMult = m != 1.0f;
	}

	void Director::UpdateLetterbox(float a_dt, float a_target)
	{
		a_target = std::clamp(a_target, 0.0f, 0.25f);
		float cur = _letterbox.load();
		cur = cur + (a_target - cur) * Damp(a_dt, 0.15f);
		if (std::abs(cur - a_target) < 0.001f) {
			cur = a_target;
		}
		_letterbox.store(cur);
	}

	void Director::DetectAxes(RE::PlayerCharacter* a_player, RE::PlayerCamera* a_camera)
	{
		auto& s = Settings::Get();
		if (s.axisMode == 0 || s.axisMode == 1) {
			_fwdCol = s.axisMode == 0 ? 1 : 0;
			_fwdSign = 1;
			_upCol = s.axisMode == 0 ? 2 : 1;
			_upSign = 1;
			return;
		}
		if (_axesLocked || !a_camera->IsInThirdPerson()) {
			return;
		}
		auto& w = a_camera->cameraRoot->world;
		Vec   toPlayer = Focus(a_player) - w.translate;
		if (toPlayer.Length() < 60.0f) {
			return;
		}
		toPlayer = Normalized(toPlayer, { 0, 1, 0 });
		int   fc = -1, fs = 1;
		float best = 0;
		for (int c = 0; c < 3; ++c) {
			float d = Column(w.rotate, c).Dot(toPlayer);
			if (std::abs(d) > best) {
				best = std::abs(d);
				fc = c;
				fs = d > 0 ? 1 : -1;
			}
		}
		if (fc < 0 || best < 0.85f) {
			_detectStreak = 0;
			return;
		}
		int   uc = -1, us = 1;
		float bestU = 0;
		for (int c = 0; c < 3; ++c) {
			if (c == fc) {
				continue;
			}
			float d = Column(w.rotate, c).z;
			if (std::abs(d) > bestU) {
				bestU = std::abs(d);
				uc = c;
				us = d > 0 ? 1 : -1;
			}
		}
		if (uc < 0 || bestU < 0.6f) {
			_detectStreak = 0;
			return;
		}
		if (fc == _fwdCol && fs == _fwdSign && uc == _upCol && us == _upSign) {
			if (++_detectStreak >= 45) {
				_axesLocked = true;
				logger::info("Camera axes detected: forward col {} sign {}, up col {} sign {}", fc, fs, uc, us);
			}
		} else {
			_fwdCol = fc;
			_fwdSign = fs;
			_upCol = uc;
			_upSign = us;
			_detectStreak = 0;
		}
	}

	RE::NiMatrix3 Director::LookRotation(const Vec3& a_forward) const
	{
		Vec f = Normalized({ a_forward.x, a_forward.y, a_forward.z }, { 0, 1, 0 });
		Vec up{ 0, 0, 1 };
		Vec r = f.Cross(up);
		if (r.Length() < 1e-3f) {
			r = { 1, 0, 0 };
		}
		r = Normalized(r, { 1, 0, 0 });
		Vec u = r.Cross(f);

		Vec cols[3];
		cols[_fwdCol] = f * static_cast<float>(_fwdSign);
		cols[_upCol] = u * static_cast<float>(_upSign);
		int rc = 3 - _fwdCol - _upCol;
		cols[rc] = cols[(rc + 1) % 3].Cross(cols[(rc + 2) % 3]);

		RE::NiMatrix3 m;
		for (int c = 0; c < 3; ++c) {
			m.entry[0][c] = cols[c].x;
			m.entry[1][c] = cols[c].y;
			m.entry[2][c] = cols[c].z;
		}
		return m;
	}

	void Director::ApplyCamera(RE::PlayerCamera* a_camera, const Vec3& a_pos, const RE::NiMatrix3& a_rot)
	{
		auto root = a_camera->cameraRoot.get();
		if (!root) {
			return;
		}
		Vec wp{ a_pos.x, a_pos.y, a_pos.z };
		if (auto parent = root->parent) {
			auto&         pw = parent->world;
			RE::NiMatrix3 inv = pw.rotate.Transpose();
			float         sc = pw.scale != 0.0f ? pw.scale : 1.0f;
			root->local.translate = (inv * (wp - pw.translate)) / sc;
			root->local.rotate = inv * a_rot;
		} else {
			root->local.translate = wp;
			root->local.rotate = a_rot;
		}
		RE::NiUpdateData ud{};
		root->Update(ud);
	}

	void Director::NotifyText(const char* a_msg)
	{
		if (Settings::Get().notifications) {
			Notify(a_msg);
		}
	}
}
