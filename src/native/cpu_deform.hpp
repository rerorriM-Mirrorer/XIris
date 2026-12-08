#pragma once

#include "../scene/skin_work.hpp"

namespace xi12::native {

void write_cpu_skin(float *position, float *normal, const float *source, const float *palette,
                    const scene::SkinWork *work, unsigned one, unsigned two, unsigned vertices,
                    bool mirror);

} // namespace xi12::native
