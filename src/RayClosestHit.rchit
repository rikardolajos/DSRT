#version 460
#extension GL_EXT_ray_tracing : enable

#include "RayPayload.glsl"

// Specialization constant should be generated from scene information
layout (constant_id = 0) const uint VERTEX_COUNT = 1;
layout (constant_id = 1) const uint INDEX_COUNT = 1;
layout (constant_id = 2) const uint MATERIAL_COUNT = 1;
layout (constant_id = 3) const uint TEXTURE_COUNT = 1;
layout (constant_id = 4) const uint MESH_COUNT = 1;

struct Vertex {
    vec3 position;
    vec3 normal;
    vec2 texcoord;
    vec3 tangent;
    vec3 binormal;
    float _padding; // To enforce same size and alignment as host
};

layout(set = 1, binding = 1, std430) readonly buffer VertexBuffer {
	Vertex vertices[VERTEX_COUNT];
} vertexBuffer;

layout(set = 1, binding = 2, std430) readonly buffer IndexBuffer {
	uint indices[INDEX_COUNT];
} indexBuffer;

struct InstanceData {
    uint verticesOffset;
    uint indicesOffset;
};

layout(set = 1, binding = 3, std430) readonly buffer InstanceDataBuffer {
	InstanceData instanceDatas[MESH_COUNT];
} instanceDataBuffer;

const uint BASE_COLOR_TEXTURE_BIT = 1 << 0;
const uint METALLIC_ROUGHNESS_TEXTURE_BIT = 1 << 1;
const uint OCCLUSION_TEXTURE_BIT = 1 << 2;
const uint EMISSIVE_TEXTURE_BIT = 1 << 3;
const uint NORMAL_TEXTURE_BIT = 1 << 4;

struct MaterialParams {
    vec3 baseColor;
    float alpha;
    float metallic;
    float roughness;
    float normalScale;
    float occlusionStrength;
    vec3 emission;
    float emissiveStrength;
    float indexOfRefraction;
    float transmission;
    float alphaCutoff;
    uint alphaMode;
    uint hasTexture;
};

struct Material {
    MaterialParams params;
    uint baseColorTextureIndex;
    uint metallicRoughnessTextureIndex;
    uint occlusionTextureIndex;
    uint emissiveTextureIndex;
    uint normalTextureIndex;
    uint _padding0;  // To enforce same size and alignment as host
    uint _padding1;
    uint _padding2;
};

layout(set = 1, binding = 4, std430) readonly buffer MaterialBuffer {
	Material materials[MATERIAL_COUNT];
} materialBuffer;

layout(set = 1, binding = 5) uniform sampler2D textures[TEXTURE_COUNT];

layout(location = 0) rayPayloadInEXT RayPayload rayPayload;
hitAttributeEXT vec3 attribs;

void main()
{
    rayPayload.hitPoint = gl_WorldRayOriginEXT + gl_WorldRayDirectionEXT * gl_HitTEXT;
}
