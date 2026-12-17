#pragma once

#include <cstdint>
#include <memory>

#include <rex/system/interfaces/graphics.h>

std::unique_ptr<rex::system::IGraphicsSystem> CreateSwitchGraphicsSystem();
void RegisterSwitchVertexShader(uint32_t object, uint32_t physical_copy);
