
module Common;

public typedef uint16_t TextureID;

// Basically just VkDrawIndexedIndirectCommand
public struct Mesh
{
    public uint32_t indexCount;
    public Atomic<uint32_t> instanceCount;
    public uint32_t firstIndex;
    public int32_t vertexOffset;
    public uint32_t firstInstance;

    public Atomic<uint32_t> meshOffset;
    public float3 bbMin;
    public float3 bbMax;
    public uint16_t lodMeshes[5];
    public uint16_t numLods;
    public uint16_t padding;
};

public struct RenderableData
{
    public uint16_t4 textureIDs_0_3;
    public uint16_t2 textureIDs_4_5;
    public uint16_t mesh;
    public uint16_t meshOverride;

    public float4 transformRow0;
    public float4 transformRow1;
    public float4 transformRow2;
};

public struct GlobalData
{
    public float4x4 projection;
    public float4x4 view;
    public float4x4 invProj;
    public float4x4 shadowViewProj;
    public float4x4 viewToShadow;
    public float4 lightPos;
    public uint16_t skybox;
    public uint16_t specular;
    public uint16_t irradiance;
    public uint16_t brdfLut;
    public uint16_t shadowMap;
};

public struct CullView
{
    public float4 frustumPlanes[6];
    public float4 cameraPos;
};

public bool isInsideFrustum(GlobalData * pGlobalData, CullView * pCullView, float4 transformRow0, float4 transformRow1, float4 transformRow2, float3 bbMin, float3 bbMax)
{
    float4x4 modelMat = float4x4(
        transformRow0,
        transformRow1,
        transformRow2,
        float4(0.0f, 0.0f, 0.0f, 1.0f));
    float3 newMin = float3(transformRow0.w, transformRow1.w, transformRow2.w);
    float3 newMax = float3(transformRow0.w, transformRow1.w, transformRow2.w);
    for (uint i = 0; i < 3; ++i)
    {
        for (uint j = 0; j < 3; ++j)
        {
            float a = modelMat[i][j] * bbMin[j];
            float b = modelMat[i][j] * bbMax[j];

            newMin[i] += min(a, b);
            newMax[i] += max(a, b);
        }
    }
    for (uint i = 0; i < 6; ++i) {
        const float4 g = pCullView->frustumPlanes[i];
        if ((dot(g, float4(newMin.x, newMin.y, newMin.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMax.x, newMin.y, newMin.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMin.x, newMax.y, newMin.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMax.x, newMax.y, newMin.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMin.x, newMin.y, newMax.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMax.x, newMin.y, newMax.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMin.x, newMax.y, newMax.z, 1.0f)) < 0.0) &&
            (dot(g, float4(newMax.x, newMax.y, newMax.z, 1.0f)) < 0.0))
        {
            return false;
        }
    }

    return true;
}

float2 signNotZero(float2 v)
{
    return float2((v.x >= 0.0f) ? 1.0f : -1.0f, (v.y >= 0.0f) ? 1.0f : -1.0f);
}

//Octahedral Encoding and Decoding Functions are from Mastering Graphics Programming With Vulkan by Marco Castorina and Gabriel Sassone, adapted from code written by Inigo Quilez
public float2 OctahedralEncode(float3 normal)
{
    float2 p = normal.xy * (1.0f / (abs(normal.x) + abs(normal.y) + abs(normal.z)));

    return (normal.z < 0.0f) ? ((1.0f - abs(p.yx)) * signNotZero(p)) : p;
}

public float3 OctahedralDecode(float2 f)
{
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    float t = max(-n.z, 0.0f);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return normalize(n);
}

public float3 ReconstructViewPosition(float2 uv, float depth, float4x4 invProj)
{
    float2 ndcXY = uv * 2.0 - 1.0;
    float4 clipPos = float4(ndcXY, depth, 1.0);

    float4 viewPos = mul(invProj, clipPos);

    return viewPos.xyz / viewPos.w;
}