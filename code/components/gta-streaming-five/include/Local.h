#pragma once

#include <cstdint>

constexpr uint32_t kBaseNumWeaponInfoBlobs = 512;
uint32_t GetNumWeaponInfoBlobs();

bool ReloadOverriddenMetaData(uint32_t globalIndex, uint32_t nameHash);
