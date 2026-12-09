#pragma once

#include <cstdint>

constexpr int kDefaultNumWeaponInfoBlobs = 512;

// kDefaultNumWeaponInfoBlobs plus the server's "CWeaponInfoBlob" increase request, see PatchWeaponLimits.cpp
uint16_t GetNumWeaponInfoBlobs();

bool ReloadOverriddenMetaData(uint32_t globalIndex, uint32_t nameHash);
