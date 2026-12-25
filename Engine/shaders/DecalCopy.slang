// Décalcomanies (DecalRenderer), avant leur passe : copie des normales du G-buffer et de la sorte de matière (alpha
// de la couleur de base). La passe les lit là pendant qu'elle réécrit les vraies : une texture ne peut pas être lue et
// écrite à la fois, et des normales (octaèdre) ne se mélangent pas par la carte graphique.

[[vk::binding(0, 0)]] Texture2D<float4> copyNormals;
[[vk::binding(1, 0)]] Texture2D<float4> copyBase;

struct CopyVertexOutput
{
    float4 position : SV_Position;
};

// Un triangle qui couvre l'écran (3 sommets, sans buffer).
[shader("vertex")]
CopyVertexOutput vertexDecalCopy(uint vertex : SV_VulkanVertexID)
{
    const float2 uv = float2(float((vertex << 1) & 2u), float(vertex & 2u));
    CopyVertexOutput output;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

struct CopyOutput
{
    float4 normals : SV_Target0;
    float kind     : SV_Target1;
};

[shader("fragment")]
CopyOutput fragmentDecalCopy(CopyVertexOutput input)
{
    const int3 texel = int3(int2(input.position.xy), 0);
    CopyOutput output;
    output.normals = copyNormals.Load(texel);
    output.kind = copyBase.Load(texel).a;
    return output;
}
