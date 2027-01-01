// Supplemental warmup entries for pipelines that no Mac warmup session
// recorded. Approved by Carter on 2027-01-01 (ARMN-315): these 144 bytes of
// guest shader code and the five draw states that use them were captured on
// the device from the opening cutscene, whose pair (vertex 1E6883FCCDE1F688,
// pixel A4A965C189287B99) is absent from metal_warmup.inc, so the iOS
// precompiled store had no translation for it and every draw of the pair was
// skipped. Nothing else belongs here: a pair a Mac warmup run can record is
// recorded there, not embedded.
struct SupplementalShader {
  uint64_t hash;
  uint32_t stage;  // 0 vertex, 1 pixel (the SDK's xenos::ShaderType)
  uint32_t count;  // guest dwords
  const uint32_t* words;
};
static constexpr uint32_t kSupplementalVertexUcode[] = {
    0x03200530, 0x00120000, 0x000000C4, 0x05100000, 0x00120000, 0x000000C2,
    0x06100000, 0x00120710, 0x00000022, 0x00100830, 0x883A3900, 0x07000000,
    0x00000800, 0x88362640, 0x00030000, 0x00800FC8, 0x00000000, 0x000000E2,
    0x3E800FC8, 0x00000000, 0x000101E2, 0x000000C8, 0x00000000, 0x000000E2,
    0x00000000, 0x00000000, 0x00000000,
};
static constexpr uint32_t kSupplementalPixelUcode[] = {
    0x00000000, 0x00C40110, 0x00000022, 0x00800FC8, 0x00000000, 0x000000E2,
    0x00000000, 0x00000000, 0x00000000,
};
static constexpr SupplementalShader kSupplementalShaders[] = {
    {0x1E6883FCCDE1F688ull, 0, 27, kSupplementalVertexUcode},
    {0xA4A965C189287B99ull, 1, 9, kSupplementalPixelUcode},
};
// The pair as drawn in the cutscene: five depth/sample/write-mask states of
// the same shaders (depth-only, depth 1x/4x, colour-written, colour-only).
static constexpr Pipeline kSupplementalPipelines[] = {
    {0xda25cafbee172a0ull, 0x1e6883fccde1f688ull, 1, 0xa4a965c189287b99ull,
     0x21400000000001ull, {0x46}, 0, 1, {0x10001, 0x10001, 0x10001, 0x10001},
     0xf, 0, {}},
    {0x6a54771f06a35026ull, 0x1e6883fccde1f688ull, 1, 0xa4a965c189287b99ull,
     0x21400000000001ull, {0x46}, 0x104, 1,
     {0x10001, 0x10001, 0x10001, 0x10001}, 0xf, 0, {}},
    {0x5012a66ecaed8e96ull, 0x1e6883fccde1f688ull, 1, 0xa4a965c189287b99ull,
     0x21400000000001ull, {0x46}, 0x104, 1,
     {0x10001, 0x10001, 0x10001, 0x10001}, 0, 0, {}},
    {0x1efba0de993b97d3ull, 0x1e6883fccde1f688ull, 1, 0xa4a965c189287b99ull,
     0x21400000010001ull, {}, 0x104, 4, {0x10001, 0x10001, 0x10001, 0x10001},
     0, 0, {}},
    {0xfcf2db01a882dc62ull, 0x1e6883fccde1f688ull, 1, 0xa4a965c189287b99ull,
     0x21400000000001ull, {}, 0x104, 1, {0x10001, 0x10001, 0x10001, 0x10001},
     0, 0, {}},
};
