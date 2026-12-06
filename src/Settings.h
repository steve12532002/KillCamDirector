#pragma once

namespace KCD
{
	// One camera set-up inside a preset. Every "a,b" value animates from a to b over the shot.
	struct Shot
	{
		float duration{ 2.0f };   // game seconds; the last shot holds until the killmove ends
		float yaw0{ 90.0f };      // camera angle around the pair, degrees.
		float yaw1{ 90.0f };      //   0 = behind the player looking at the enemy, 90 = side, 180 = behind the enemy
		float dist0{ 180.0f };    // distance from the pair's centre (game units, ~1.4 cm each)
		float dist1{ 180.0f };
		float height0{ 15.0f };   // height relative to the pair's chest height
		float height1{ 15.0f };
		float lookAt{ 0.5f };     // 0 = look at the player, 1 = look at the enemy
		float fov0{ 0.0f };       // 0 = keep the game's FOV
		float fov1{ 0.0f };
		int   side{ 0 };          // 0 = random, 1 = right, -1 = left, 2 = same side as previous shot
		float blend{ 0.35f };     // seconds to move from the previous shot; 0 = hard cut
		int   anchor{ 0 };        // 0 = yaw measured around the pair (0 = behind you),
		                          // 1 = yaw measured from the way your body faces (180 = in front of your face)
	};

	struct Preset
	{
		std::string       name;
		std::string       file;
		float             letterbox{ 0.10f };    // fraction of screen height per bar
		bool              shuffle{ false };      // play the shots in a random order (the last one stays last)
		bool              cutOnHit{ false };     // every hit cuts straight to the next shot
		float             hold{ 0.0f };          // seconds the camera stays on the final shot after the killmove ends
		std::string       title;                 // big text over the final shot (e.g. FATALITY)
		std::uint32_t     titleColor{ 0xB01010 };
		float             darken{ 0.0f };        // dark screen edges, 0..1
		float             shake{ 0.0f };         // handheld camera shake (game units)
		std::vector<Shot> shots;
	};

	class Settings
	{
	public:
		static Settings& Get()
		{
			static Settings s;
			return s;
		}

		void Load();
		void SaveUser();
		void LoadPresets();

		const Preset* PickPreset();  // honours presetMode
		const Preset* FindPreset(const std::string& a_name) const;

		// [General]
		bool        enabled{ true };
		std::string preset{ "Random" };  // preset name or "Random"
		bool        notifications{ true };
		bool        hideUI{ true };
		bool        zanPairsOnly{ true };  // paired animations without the killmove flag: only Zan's executions  // hide the HUD and other on-screen menus while the killmove camera runs
		bool        forceThirdPerson{ true };
		float       maxPartnerDistance{ 600.0f };
		float       smoothing{ 0.10f };   // seconds, camera follow smoothing
		float       blendOut{ 0.45f };    // seconds to hand the camera back
		float stopDelay{ 0.50f };
		float distanceScale{ 1.0f };  // multiplies every preset distance
		bool  autoZoom{ true };       // move in when the actors are close, out when far apart
		bool  preferFace{ true };     // random side picks the side that shows your character's face
		float minHeight{ 35.0f };
		bool  collision{ true };      // keep the camera out of walls in tight spaces
		float collisionMargin{ 20.0f };
		bool  interiorStatic{ true }; // indoors: hold one calm shot from the most open side of the room
		int   collisionLayer{ 36 };   // havok layer used for the wall check (36 = camera sphere)     // camera never goes lower than this above the actors' feet // seconds the killmove must be over before the camera lets go
		// letterbox override: -1 = use preset
		float letterboxOverride{ -1.0f };
		// [SlowMotion] - applies to every preset
		int   slowMode{ 1 };          // 0 = off, 1 = on each hit / kill (finisher), 2 = whole killmove
		float slowScale{ 0.25f };     // game speed while slow
		float slowDuration{ 0.9f };   // real seconds per hit
		// [Title] the big title over a preset's final shot (presets that have Title=)
		int   titleStyle{ 1 };     // 0 = off, 1 = FATALITY image, 2 = 斬 image, 3 = the preset's text
		float titleSize{ 1.0f };   // multiplies the title's size
		// [Debug]
		int  axisMode{ -1 };  // -1 auto-detect, 0 = +Y forward, 1 = +X forward
		bool verbose{ false };

		std::vector<Preset> presets;

	private:
		Settings() = default;
	};
}
