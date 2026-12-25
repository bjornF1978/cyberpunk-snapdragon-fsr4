// Tests the menu's groups (off, recommended or medium and high, custom) with made-up figures, and saves pictures of the menu to look at.
// Each part is a new process, as when the game starts again. Works in the test folder only. Run with: test.ps1 menu
#include <windows.h>
#include <cstdio>
#include <string>
#include <utility>

static int wrong = 0;
static void check(bool good, const char *what) { printf("%s: %s\n", good ? "ok" : "WRONG", what); wrong += !good; }
static std::wstring folder, ini;
static int read(const wchar_t *key) { return int(GetPrivateProfileIntW(L"npu-fsr4", key, -1, ini.c_str())); }
static bool is(const wchar_t *key, const wchar_t *value)
{
	wchar_t text[40];
	GetPrivateProfileStringW(L"npu-fsr4", key, L"", text, 40, ini.c_str());
	return !wcscmp(text, value);
}
static void put(const wchar_t *key, const std::wstring &value) { WritePrivateProfileStringW(L"npu-fsr4", key, value.c_str(), ini.c_str()); }
static void put(const wchar_t *key, int value) { put(key, std::to_wstring(value)); }
static std::string all()                             // the settings in use, without the groups' own lines
{
	std::string s;
	for (const wchar_t *k : {L"opt_gi", L"opt_local_shadows", L"opt_clouds", L"opt_probes", L"opt_water", L"opt_water_ripples", L"opt_cas",
		L"less_detail", L"less_detail_people", L"less_detail_decals", L"less_detail_light", L"look", L"every_other", L"face_count", L"face_distance", L"eyes",
		L"sharp_faces", L"scene_colour", L"scene_people", L"own_floors", L"vistas", L"vistas_hues", L"own_puddles", L"own_pools", L"own_pool_amount", L"own_ripples",
		L"sharpness", L"glint_fix"}) s += std::to_string(read(k)) + " ";
	return s;
}
static void (*menu)(int, const float *, double, float);
static int (*rowNow)();
static int (*picture)(const wchar_t *);
static void key(int k, int times = 1) { while (times--) menu(k, nullptr, 0, 0); }
static void (*loads)(int, int, int);
static bool go(int row)                              // to this row, on whichever page; false when it cannot be reached
{
	for (int page = 0; page < 3; ++page, key(VK_TAB))
		for (int i = 0; i < 25; ++i) { if (rowNow() == row) return true; key(VK_DOWN); }
	return false;
}
// the rows' numbers, as in overlay.cpp
enum { kPages, kUpscaler, kMaximum, kBetween, kSharpness, kGlintFix, kCorner, kThrough, kPageUp, kPageDown,
	kScene, kColour, kWho, kFloors, kVistas, kVistasHues, kFaces, kModel, kEvery, kCount, kRange, kSharp, kEyes,
	kWater, kPools, kMost, kMirror, kWaves,
	kPerformance, kOpt0, kOptLast = kOpt0 + 6, kCoarse, kPeople, kDecals, kLight, kItems };

static const float played[7] = {.53f, .147f, .15f, .204f, .02f, .02f, 0};     // ms of each effect, from a real round at 47.8 FPS

static int part(int number)
{
	HMODULE dll = LoadLibraryW(L"libxess.dll");
	if (!dll) return printf("our DLL does not load\n"), 1;
	menu = reinterpret_cast<decltype(menu)>(GetProcAddress(dll, "npuFsr4Menu"));
	rowNow = reinterpret_cast<decltype(rowNow)>(GetProcAddress(dll, "npuFsr4MenuRow"));
	picture = reinterpret_cast<decltype(picture)>(GetProcAddress(dll, "npuFsr4MenuPicture"));
	loads = reinterpret_cast<decltype(loads)>(GetProcAddress(dll, "npuFsr4SetLoads"));
	if (!menu || !rowNow || !picture || !loads) return printf("the menu's test functions are missing\n"), 1;
	const auto save = [](const wchar_t *name) { check(picture((folder + name).c_str()) != 0, "a picture of the menu"); };
	menu(0, played, 47.8, .1f);
	if (number == 0) {                                 // the first start, without a file
		check(read(L"group_performance") == 0 && read(L"group_faces") == 1 && read(L"group_scene") == 1 && read(L"group_water") == 1,
			"without a file every group is Recommended but Performance tweaks, which is Off, and that is saved");
		check(read(L"opt_gi") == 0 && read(L"opt_cas") == 0 && read(L"less_detail") == 0 && read(L"less_detail_light") == 0, "with no tweak on");
		check(read(L"look") == 2 && read(L"scene_colour") == 3 && read(L"own_pools") == 2 && read(L"internal_share") == 1, "and what is recommended in the others");
		return wrong;
	}
	if (number == 4) {                                 // the rows of the faces
		go(kFaces); key(VK_LEFT, 2); key(VK_RIGHT, 2);
		check(read(L"look") == 2 && read(L"group_faces") == 2, "Custom comes back as it was left: half detail");
		go(kModel); save(L"menu_18_faces.bmp");
		key(VK_RIGHT); save(L"menu_19_full_detail.bmp");
		check(read(L"look") == 1 && read(L"last_look") == 1, "right: full detail");
		key(VK_RIGHT);
		check(read(L"look") == 1, "and no further");
		key(VK_LEFT);
		check(read(L"look") == 2, "left: half detail");
		key(VK_LEFT);
		check(read(L"look") == 0 && read(L"last_look") == 2, "left again: off");
		key(VK_RIGHT);
		check(read(L"look") == 2, "and half detail again");
		check(read(L"every_other") == 1 && read(L"face_count") == 3 && read(L"face_distance") == 1 && read(L"eyes") == 1 && read(L"sharp_faces") == 0, "the other rows of Faces keep their own");
		return wrong;
	}
	if (number == 1) {                                 // the next start
		const std::string first = all();
		go(kPerformance);
		save(L"menu_0_first_start.bmp");
		key(VK_NEXT); key(VK_NEXT);                      // a key turns the water off and on: the tweaks stay off
		check(all() == first, "a key off and on: all as at the first start");
		key(VK_LEFT);
		check(all() == first, "nothing before Off");
		key(VK_RIGHT);
		check(read(L"group_performance") == 1 && read(L"opt_gi") == 1 && read(L"opt_cas") == 1 && read(L"less_detail") == 2 && read(L"less_detail_people") == 0
			&& read(L"less_detail_decals") == 0 && read(L"less_detail_light") == 1, "Medium: half rate, and less detail where it hardly shows");
		const std::string before = all();
		key(VK_RIGHT);
		check(read(L"group_performance") == 3 && read(L"opt_gi") == 1 && read(L"less_detail") == 3 && read(L"less_detail_people") == 0 && read(L"less_detail_decals") == 1
			&& read(L"less_detail_light") == 1 && !go(kCoarse), "High: more of it, the rows still closed");
		go(kPerformance); save(L"menu_1_high.bmp");
		key(VK_LEFT);
		check(all() == before, "and Medium again");
		check(go(kPerformance), "the Performance row is there");
		check(!go(kOpt0) && !go(kCoarse) && !go(kModel) && !go(kColour), "the rows of closed groups are skipped");
		check(go(kCorner) && go(kPageDown) && go(kUpscaler) && go(kSharpness), "the open rows are not");
		go(kPerformance);
		save(L"menu_1_medium.bmp");
		menu(0, played, 38, 4);
		save(L"menu_2_processor_limits.bmp");
		menu(0, played, 0, .1f);                         // the game's own menus: no FPS figures
		save(L"menu_6_not_playing.bmp");
		menu(0, played, 47.8, .1f);
		go(kCorner); key(VK_LEFT, 5);
		check(read(L"corner") == 0, "the status can be off");
		key(VK_RIGHT);
		check(read(L"corner") == 1, "or only FPS and load");
		save(L"menu_14_only_load.bmp");
		if (const auto problem = reinterpret_cast<void (*)(int, int)>(GetProcAddress(dll, "npuFsr4SetProblem"))) {     // how FSR 4 tells how it is
			go(kUpscaler);
			problem(0, 0); save(L"menu_15_on.bmp");
			problem(3, 28); save(L"menu_16_paused.bmp");
			key(VK_END); save(L"corner_5_paused.bmp");
			menu(0, played, 47.8, .1f); go(kCorner); key(VK_RIGHT); key(VK_END);
			problem(1, 0); save(L"corner_6_loading.bmp");
			menu(0, played, 47.8, .1f); go(kUpscaler); key(VK_RIGHT); save(L"menu_17_off.bmp");
			key(VK_END); save(L"corner_7_off.bmp");
			menu(0, played, 47.8, .1f); go(kUpscaler); key(VK_RIGHT);
			go(kCorner); key(VK_LEFT);
			problem(-1, 0);
		}
		else check(false, "npuFsr4SetProblem is missing");
		key(VK_END); loads(61, 97, 34); save(L"corner_4_only_load.bmp"); key(VK_END);
		go(kThrough); key(VK_RIGHT, 2);
		check(read(L"corner_through") == 2, "the corner half see-through");
		save(L"menu_19_through.bmp");
		key(VK_LEFT, 2); go(kCorner); key(VK_END);
		menu(0, played, 47.8, .1f); key(VK_RIGHT);
		check(read(L"corner") == 2, "or all of it");
		key(VK_RIGHT);
		check(read(L"corner") == 3, "the status can have the FPS of each group");
		key(VK_END); save(L"corner_1_groups.bmp");
		menu(0, played, 47.8, .1f); key(VK_RIGHT);
		check(read(L"corner") == 4, "or of each part");
		key(VK_END); save(L"corner_2_parts.bmp");
		menu(0, played, 47.8, .1f); go(kPerformance);
		menu(0, played, 47.8, .1f);
		key(VK_RIGHT);
		const std::string high = all();
		key(VK_RIGHT);
		check(read(L"group_performance") == 2 && read(L"group_faces") == 1 && read(L"group_scene") == 1 && read(L"group_water") == 1, "after High comes Custom, for that group only");
		check(all() == high, "which begins with the settings of High");
		if (all() != high) printf("%s\n%s\n", high.c_str(), all().c_str());
		key(VK_RIGHT);
		check(read(L"group_performance") == 2, "and nothing after it");
		for (int row = kOpt0; row <= kOptLast; ++row) if (!go(row)) check(false, "every row of Performance is shown");
		go(kPerformance);
		save(L"menu_3_performance_custom.bmp");
		go(kOpt0); key(VK_LEFT);                         // one of the chosen ones
		check(read(L"opt_gi") == 0, "a row changes");
		key(VK_LEFT);
		check(read(L"opt_gi") == 0, "and no further than every picture");
		for (int row = kCoarse; row <= kLight; ++row) if (!go(row)) check(false, "every row of Less detail is shown");
		go(kCoarse); key(VK_LEFT, 2);
		check(read(L"less_detail") == 1, "another too");
		go(kPeople); key(VK_RIGHT, 3);
		check(read(L"less_detail_people") == 2, "less detail on cars but not on people");
		go(kDecals); key(VK_RIGHT);
		check(read(L"less_detail_decals") == 1, "less detail on decals");
		key(VK_RIGHT, 2);
		check(read(L"less_detail_decals") == 1, "and no more than on");
		go(kLight); key(VK_RIGHT, 3);
		check(read(L"less_detail_light") == 2, "less detail in the light: in more places");
		save(L"menu_9_coarse.bmp");
		key(VK_PRIOR);                                   // Page Up is the light's detail here
		check(read(L"less_detail_light") == 0, "a key turns the light's row off");
		key(VK_PRIOR);
		check(read(L"less_detail_light") == 2, "and on again as it was");
		go(kDecals); key(VK_LEFT, 2); go(kLight); key(VK_LEFT, 2); go(kPeople); key(VK_LEFT, 2);
		check(read(L"less_detail_people") == 0 && read(L"less_detail_decals") == 0 && read(L"less_detail_light") == 0, "and all three off");
		go(kPerformance); key(VK_LEFT, 2);
		check(all() == before, "Medium puts back what is in it");
		key(VK_LEFT);
		check(read(L"opt_gi") == 0 && read(L"opt_cas") == 0 && read(L"less_detail") == 0 && read(L"less_detail_light") == 0 && read(L"scene_colour") == 3, "Off: all off, and only this group");
		save(L"menu_4_performance_off.bmp");
		key(VK_RIGHT, 3);
		check(read(L"opt_gi") == 0 && read(L"opt_cas") == 1 && read(L"less_detail") == 1, "Custom again: the user's own are back");
		go(kFaces); key(VK_RIGHT);
		for (int row = kModel; row <= kEyes; ++row) if (!go(row)) check(false, "every row of Faces is shown");
		go(kSharp); save(L"menu_14_sharper.bmp");
		check(read(L"sharp_faces") == 1, "Sharper faces on at first");
		key(VK_LEFT);
		check(read(L"sharp_faces") == 0, "and off");
		go(kPageDown); key(VK_RIGHT);
		key(VK_LEFT, 4);                                 // from the faces' skin back to the performance tweaks
		check(is(L"page_down", L"performance"), "Page Down is Performance tweaks here");
		key(VK_NEXT);
		check(read(L"group_performance") == 0 && read(L"less_detail") == 0 && read(L"opt_cas") == 0, "a key turns them off");
		key(VK_NEXT);
		check(read(L"group_performance") == 2 && read(L"less_detail") == 1 && read(L"opt_cas") == 1, "and on again");
		key(VK_LEFT, 2);                                 // and now all but FSR 4
		check(is(L"page_down", L"all_but_fsr4"), "the file has the key's action by name");
		check(read(L"group_water") == 1 && !go(kWaves), "Water puddles is Recommended, its row closed");
		go(kWater); key(VK_RIGHT);
		check(read(L"group_water") == 2 && read(L"own_ripples") == 0 && go(kWaves), "Custom opens the waves, off as before");
		key(VK_RIGHT);
		check(read(L"own_ripples") == 1 && read(L"own_puddles") == 1 && read(L"own_pools") == 2 && read(L"own_pool_amount") == 1, "the waves on, and nothing else of the water");
		save(L"menu_20_waves.bmp");
		for (int row = kPools; row <= kWaves; ++row) if (!go(row)) check(false, "every row of the puddles is shown");
		go(kMirror); key(VK_LEFT);
		check(read(L"own_puddles") == 0 && read(L"own_pools") == 2, "the reflections off, the extra puddles stay");
		save(L"menu_21_no_reflections.bmp");
		key(VK_RIGHT); go(kPools); key(VK_LEFT, 3);
		check(read(L"own_puddles") == 1 && read(L"own_pools") == 0, "the extra puddles off, the reflections on");
		key(VK_RIGHT);
		check(read(L"own_pools") == 1, "or only after rain");
		key(VK_RIGHT, 2);
		check(read(L"own_pools") == 2, "or always, and no more");
		go(kMost); key(VK_RIGHT, 2);
		check(read(L"own_pool_amount") == 2, "a lot of them");
		key(VK_LEFT, 3);
		check(read(L"own_pool_amount") == 0, "or little");
		key(VK_RIGHT);
		go(kWater); key(VK_LEFT);
		check(read(L"group_water") == 1 && read(L"own_ripples") == 0, "Recommended is without the waves");
		go(kWater); key(VK_LEFT, 2); go(kBetween); key(VK_RIGHT);
		const std::string mine = all();
		key(VK_NEXT);
		check(read(L"group_performance") == 0 && read(L"group_faces") == 0 && read(L"group_scene") == 0 && read(L"group_water") == 0, "a key turns off every group");
		check(read(L"opt_gi") == 0 && read(L"less_detail") == 0 && read(L"look") == 0 && read(L"scene_colour") == 0 && read(L"own_puddles") == 0 && read(L"own_floors") == 0, "with all there is in them");
		check(read(L"glint_fix") == 1 && read(L"own_frames") == 0 && read(L"internal_share") == 1 && read(L"groups_were") == 7, "and leaves what stands under FSR 4");
		save(L"menu_13_only_fsr4.bmp");
		key(VK_END); save(L"corner_3_only_fsr4.bmp"); key(VK_END);
		key(VK_NEXT);
		check(all() == mine && read(L"group_water") == 0 && read(L"group_performance") == 2 && read(L"groups_were") == -1, "back: those that were on, as they were, and no more");
		go(kWater); key(VK_RIGHT, 2);
		check(read(L"group_water") == 2 && read(L"own_ripples") == 1, "Custom again: still the waves");
		key(VK_LEFT);
		check(read(L"group_water") == 1 && read(L"own_puddles") == 1 && read(L"own_pools") == 2 && read(L"own_pool_amount") == 1 && read(L"own_ripples") == 0, "and Recommended water");
		go(kBetween); key(VK_LEFT);
		go(kPageDown); key(VK_LEFT, 3);                  // only FPS and load
		const int corner = read(L"corner");
		key(VK_NEXT);
		check(corner != 1 && read(L"corner") == 1, "a key shows only FPS and load");
		key(VK_NEXT);
		check(read(L"corner") == corner, "and what was there before");
		go(kPageDown); key(VK_RIGHT, 8);
		check(is(L"page_down", L"water"), "the keys' choices go round");
		check(read(L"own_frames") == 1, "the pictures in between are our own at first");
		go(kBetween); key(VK_RIGHT);
		check(read(L"own_frames") == 0, "or AMD's");
		save(L"menu_18_between.bmp");
		key(VK_LEFT);
		check(read(L"own_frames") == 1, "and our own again");
		go(kScene); key(VK_RIGHT);
		for (int row = kColour; row <= kVistasHues; ++row) if (!go(row)) check(false, "every row of Scene is shown");
		check(read(L"scene_people") == 1 && read(L"own_floors") == 1, "people are half way at first, the floors glossier");
		go(kWho); key(VK_RIGHT, 2);
		check(read(L"scene_people") == 2, "or as in the game, and no more");
		key(VK_LEFT, 3);
		check(read(L"scene_people") == 0 && read(L"scene_colour") == 3, "or like the rest");
		key(VK_RIGHT);
		go(kFloors); key(VK_LEFT); key(VK_RIGHT);
		check(read(L"own_floors") == 1, "glossier floors: on");
		key(VK_RIGHT, 2);
		check(read(L"own_floors") == 1, "and no more than on");
		save(L"menu_7_floors.bmp");
		key(VK_LEFT, 2);
		check(read(L"own_floors") == 0, "or off");
		check(read(L"vistas") == 1 && read(L"vistas_hues") == 0, "the photo look is low at first, in the game's hues");
		go(kVistas); key(VK_RIGHT, 4);
		check(read(L"vistas") == 3, "or more, high at the most");
		key(VK_LEFT);
		save(L"menu_19_photo_look.bmp");
		go(kVistasHues); key(VK_RIGHT);
		check(read(L"vistas") == 2 && read(L"vistas_hues") == 1, "and with hues as in photos");
		save(L"menu_20_photo_look_colours.bmp");
		go(kScene); key(VK_LEFT);
		check(read(L"vistas") == 1 && read(L"vistas_hues") == 0, "Recommended has it low");
		key(VK_RIGHT);
		check(read(L"vistas") == 2 && read(L"vistas_hues") == 1, "and Custom remembers it");
		go(kWho); save(L"menu_8_people.bmp");
		go(kModel);
		save(L"menu_5_all_custom.bmp");
		return wrong;
	}
	if (number == 2) {                                 // and the next
		check(read(L"group_performance") == 2 && read(L"opt_gi") == 0 && read(L"opt_cas") == 1 && go(kOpt0), "Custom is remembered after a restart");
		go(kPerformance); key(VK_LEFT, 3);
		return wrong;
	}
	if (number == 3) {
		check(!go(kOpt0) && read(L"opt_cas") == 0, "so is Off");
		go(kWater); key(VK_RIGHT);
		check(read(L"group_water") == 2 && read(L"own_ripples") == 1, "and that the waves were on in Custom");
		key(VK_LEFT);
		go(kPerformance); key(VK_RIGHT, 3);
		check(read(L"opt_gi") == 0 && read(L"opt_cas") == 1 && read(L"less_detail") == 1, "with the user's own kept meanwhile");
		key(VK_NEXT);                                    // Page Down is the Water group here
		check(read(L"group_water") == 0 && read(L"own_puddles") == 0 && read(L"own_pools") == 0, "a key turns a whole group off");
		key(VK_NEXT);
		check(read(L"group_water") == 1 && read(L"own_puddles") == 1 && read(L"own_pools") == 2 && read(L"own_ripples") == 0, "and back to the choice before");
		return wrong;
	}
	if (number == 5) {                                 // Recommended in the file, but with what an older version recommended
		go(kCorner); key(VK_RIGHT);                      // any change writes the file
		check(read(L"face_count") == 3 && read(L"sharp_faces") == 1 && read(L"scene_people") == 1 && read(L"vistas") == 1 && read(L"vistas_hues") == 0
			&& read(L"own_ripples") == 0 && read(L"less_detail_light") == 1, "Recommended means what this version recommends");
		check(read(L"group_faces") == 1 && read(L"group_scene") == 1 && read(L"group_water") == 1, "and stays Recommended");
		check(read(L"group_performance") == 1 && read(L"less_detail") == 2 && read(L"group_less_detail") == -1, "the two groups of 1.50, both Recommended, are Medium now");
		return wrong;
	}
	if (number == 6) {                                 // written by hand: numbers and names out of range
		go(kCorner); key(VK_RIGHT);
		check(read(L"group_performance") == 2, "the two groups of 1.50, one Custom and one Off, are Custom now");
		check(read(L"opt_gi") == 1 && read(L"opt_cas") == 0, "every other picture, and the game's sharpening on");
		check(read(L"sharpness") == 3 && read(L"less_detail") == 4 && read(L"face_count") == 1 && is(L"page_up", L"nothing"), "numbers and names out of range do no harm");
		return wrong;
	}
	if (number == 7) {                                 // the pages, and that every text has room
		go(kUpscaler); key(VK_TAB);
		check(rowNow() == kScene, "Tab goes to the next page, to its first row");
		key(VK_UP);
		check(rowNow() == kPages, "above it stand the pages");
		save(L"menu_22_pages.bmp");
		key(VK_RIGHT); key(VK_DOWN);
		check(rowNow() == kPerformance, "right turns the page there");
		for (const int group : {kPerformance, kScene, kFaces, kWater}) { go(group); key(VK_RIGHT, 3); }
		go(kScene); save(L"menu_23_effects.bmp"); go(kPerformance); save(L"menu_24_performance.bmp"); go(kUpscaler); save(L"menu_25_fsr4.bmp");
		int without = 0;
		for (int row = kPages; row < kItems; ++row) {
			if (!go(row)) { check(false, "every row can be reached"); continue; }
			for (int i = 0; i < (row == kPageUp ? 25 : 5); ++i) {
				key(VK_RIGHT);
				if (!picture((folder + L"menu_room.bmp").c_str())) printf("no room: row %d, choice %d\n", row, i), ++without;
			}
		}
		check(!without, "every row and its help have room");
		return wrong;
	}
	if (number == 8) {                                 // the README's picture: every group open, and Performance tweaks at Medium
		go(kPerformance); key(VK_RIGHT);      // the others are at Recommended from the start
		go(kScene); save(L"readme_2.bmp"); go(kPerformance); save(L"readme_3.bmp"); go(kUpscaler); save(L"readme_1.bmp");
		return wrong;
	}
	return 1;
}
static bool run(int number)
{
	wchar_t self[MAX_PATH], line[MAX_PATH + 10];
	GetModuleFileNameW(nullptr, self, MAX_PATH);
	swprintf_s(line, L"\"%ls\" %d", self, number);
	STARTUPINFOW s{sizeof s};
	PROCESS_INFORMATION p{};
	fflush(stdout);
	if (!CreateProcessW(self, line, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &s, &p)) return false;
	DWORD code = 1;
	WaitForSingleObject(p.hProcess, 30000);
	GetExitCodeProcess(p.hProcess, &code);
	CloseHandle(p.hThread);
	CloseHandle(p.hProcess);
	return code == 0;
}

int main(int count, char **arguments)
{
	wchar_t place[MAX_PATH];
	if (!GetEnvironmentVariableW(L"NPU_FSR4_TEST", place, MAX_PATH)) return printf("Run it with test.ps1\n"), 1;
	folder = std::wstring(place) + L"\\";
	ini = folder + L"settings.ini";
	if (count > 1) {
		const int result = part(atoi(arguments[1]));
		fflush(stdout);
		TerminateProcess(GetCurrentProcess(), UINT(result));
	}
	const std::wstring kept = folder + L"settings_kept.ini";
	CopyFileW(ini.c_str(), kept.c_str(), FALSE);
	DeleteFileW(ini.c_str());
	const auto next = [](int number) { if (!run(number)) check(false, "a part of the test"); };
	next(0);
	put(L"page_up", L"light");
	put(L"page_down", L"water");
	for (int i = 1; i <= 4; ++i) next(i);
	for (const wchar_t *g : {L"group_faces", L"group_scene", L"group_water", L"group_performance", L"group_less_detail"}) put(g, 1);
	for (const auto &[k, v] : {std::pair{L"look", 1}, {L"every_other", 0}, {L"face_count", 2}, {L"sharp_faces", 0}, {L"scene_people", 2}, {L"vistas", 0}, {L"vistas_hues", 1},
		{L"own_ripples", 1}, {L"less_detail", 4}, {L"less_detail_light", 0}, {L"corner", 0}}) put(k, v);
	next(5);
	for (const wchar_t *g : {L"group_performance", L"group_faces"}) put(g, 2);
	put(L"group_less_detail", 0);
	for (const auto &[k, v] : {std::pair{L"opt_gi", 2}, {L"opt_cas", 0}, {L"sharpness", 9}, {L"less_detail", 7}, {L"face_count", 0}}) put(k, v);
	put(L"page_up", L"no such thing");
	next(6);
	next(7);
	DeleteFileW(ini.c_str());
	next(8);
	CopyFileW(kept.c_str(), ini.c_str(), FALSE);
	DeleteFileW(kept.c_str());
	printf(wrong ? "%d WRONG\n" : "all right\n", wrong);
	return wrong != 0;
}
