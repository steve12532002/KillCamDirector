#pragma once

namespace Zan
{
	struct Settings
	{
		static Settings& Get()
		{
			static Settings s;
			return s;
		}

		bool          enabled{ true };
		std::uint32_t executeKey{ 0x2F };  // V (DirectInput scan code; mouse buttons 256+)
		float         healthThreshold{ 0.25f };
		float         range{ 260.0f };
		float         cone{ 70.0f };
		bool          creatures{ true };  // creatures can be executed too (with creature killmoves only)
		bool          sneakExecute{ true };  // sneaking and unseen: any health, sneak killmoves only
		bool          dismember{ true };        // Flesh and Steel: cut a limb or the head of the killmove's victim
		float         dismemberChance{ 0.6f };  // of a killmove ending with a cut
		float         decapShare{ 0.4f };       // of the cuts, how many take the head (the rest an arm or a leg)
		bool          pullIn{ true };     // place the enemy in front of the player before the pair (the player is not dragged)

		// how often each source is chosen (relative); 0 = never
		int weightVanilla{ 1 };
		int weightLowBlow{ 1 };
		int weightThicc{ 1 };
		int noRepeat{ 4 };  // the last N animations are skipped while others are available

		bool  markerEnabled{ true };
		float markerSize{ 40.0f };
		float markerOffsetX{ 70.0f };
		float markerOffsetY{ 0.0f };
		float markerHeight{ 28.0f };
		int   markerR{ 255 }, markerG{ 50 }, markerB{ 20 };

		std::string blocked;  // editor IDs the player blocked, comma separated

		// custom killmoves per weapon keyword ("Unarmed" for fists): animation events. Empty = automatic.
		std::map<std::string, std::set<std::string>> custom;

		void Load();
		void Save() const;
		void SaveCustom() const;
	};
}
