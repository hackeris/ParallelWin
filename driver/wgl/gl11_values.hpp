#pragma once

#include <cstdint>

namespace pntgl {
enum class Vector : uint32_t {
#define GL11_ENTRY(name) name,
#include "gl11_vectors.inc"
};

constexpr uint32_t light_size(GLenum pname)
{
    switch (pname) {
    case GL_DIFFUSE: case GL_AMBIENT: case GL_SPECULAR: case GL_POSITION: return 4;
    case GL_SPOT_DIRECTION: return 3;
    default: return 1;
    }
}

constexpr uint32_t material_size(GLenum pname)
{
    switch (pname) {
    case GL_DIFFUSE: case GL_AMBIENT: case GL_SPECULAR:
    case GL_EMISSION: case GL_AMBIENT_AND_DIFFUSE: return 4;
    case GL_COLOR_INDEXES: return 3;
    default: return 1;
    }
}

constexpr uint32_t texgen_size(GLenum pname)
{
    return pname == GL_EYE_PLANE || pname == GL_OBJECT_PLANE ? 4 : 1;
}

// These state queries produce a variable-length list, not a single integer.
constexpr GLenum size_query(GLenum name)
{
    switch (name) {
    case GL_COMPRESSED_TEXTURE_FORMATS: return GL_NUM_COMPRESSED_TEXTURE_FORMATS;
    case GL_PROGRAM_BINARY_FORMATS: return GL_NUM_PROGRAM_BINARY_FORMATS;
    case GL_SHADER_BINARY_FORMATS: return GL_NUM_SHADER_BINARY_FORMATS;
    default: return 0;
    }
}
} // namespace pntgl
