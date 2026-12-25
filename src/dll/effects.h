// The way to the graphics effects, a RED4ext plugin of its own (effects\ in the source). All of it works without them.
#pragma once
#include "../common/effects_api.h"
#include "mod.h"

namespace effects {
// One of its functions, or null while it is not loaded. RED4ext never unloads a plugin while the game runs.
template <class F> F *function(const char *name)
{
	const HMODULE module = GetModuleHandleW(kFile);
	return module ? reinterpret_cast<F *>(GetProcAddress(module, name)) : nullptr;
}
}
