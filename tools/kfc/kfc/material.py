# SPDX-License-Identifier: MIT
"""Structural checks on keen::RenderMaterialResource, as decoded by blob.Decoder.

The same rules run over the game's own materials and over what kiln-vfxcook writes, so "passes" means the output has the shape the game's data has. Every
rule holds for all 3,458 materials of client 26430625 (docs/re/vfx.md section 5): the game's own, read with Kfc.unpatched where a
mod loader patched the installed archive (a mod's material, written by another tool, can break a rule here and still load: an EML body
texture mod's four player materials have another sort key on their mip tails). check_material(strict=True) adds what the builder promises on top.
"""
import math
import struct

from .adding import sum  # match Python 3.14 float rounding across 3.10+

BLOCKS = {"Pbr": (0x1220f31f, 244), "TerraformingCursor": (0x6abb496a, 44), "SkyTexture": (0x6062cc91, 12)}
BLOCK_BYTES = {"BC1_RGB_unorm_block": 8, "BC1_RGB_srgb_block": 8, "BC4_unorm_block": 8, "BC5_unorm_block": 16, "BC6H_ufloat_block": 16, "BC7_unorm_block": 16, "BC7_srgb_block": 16}
CHAIN_CATEGORY = 1840640251
TAIL_CATEGORY = 1185060183
MAX_FEEDBACK_IMAGES = 8   # the loader aborts beyond it
MAX_MIP_RANGES = 16       # the texture system aborts beyond it

# keen::PbrRfxRenderMaterial's texture and feedback slots
PBR_TEXTURES = {0x04, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x4c, 0x50, 0x70, 0x74, 0x78, 0x80, 0x84, 0x88, 0xa4, 0xb8, 0xbc}
PBR_FEEDBACKS = {0x08, 0x64, 0x68, 0xcc}
BLEND = 0x04
ALBEDO, NORMAL, EMISSIVE, PARAMS, HEIGHT, ANISOTROPY = 0x14, 0x1c, 0x24, 0x2c, 0x34, 0x4c
ALBEDO1, NORMAL1, EMISSIVE1, PARAMS1, HEIGHT1, ANISOTROPY1 = 0x18, 0x20, 0x28, 0x30, 0x38, 0x50
PICTURES = (ALBEDO1, NORMAL1, EMISSIVE1, PARAMS1)  # with kiln-vfxcook, on a material of one layer: its shader's own pictures, in order
ANISOTROPY_STRENGTH, ANISOTROPY_STRENGTH1 = 0x54, 0x58
TINT_BITS, TINT_MASKS = 0x6c, (0x70, 0x74, 0x78)  # layer 0: bit i goes with mask i
TINT_BITS1, TINT_MASKS1 = 0x7c, (0x80, 0x84, 0x88)  # layer 1: bit i goes with mask i
HEIGHT_BLENDING_RANGE1 = 0x90
TRANSLUCENCY = 0xa4  # with kiln-vfxcook: the map of subsurface
OVERLAY_NORMAL, OVERLAY_AO, OVERLAY_SWIZZLE = 0xb8, 0xbc, 0xc0
FB_LAYER0, FB_LAYER1, FB_BLEND, FB_OVERLAY = 0x64, 0x68, 0x08, 0xcc
LAYER0_SLOTS = {EMISSIVE, ALBEDO, NORMAL, PARAMS, HEIGHT, *TINT_MASKS, ANISOTROPY}
LAYER1_SLOTS = {EMISSIVE1, ALBEDO1, NORMAL1, PARAMS1, HEIGHT1, *TINT_MASKS1, ANISOTROPY1}
OVERLAY_SLOTS = {OVERLAY_NORMAL, OVERLAY_AO}
FLAG = {"EnableDissolve": 1 << 0, "EnableHashedAlpha": 1 << 1, "EnableGradientMap": 1 << 2, "SampleAo": 1 << 3, "SampleOpacity": 1 << 4, "EnableContactShadows": 1 << 5,
        "EnableAnisotropicSpecular": 1 << 6, "FlipBackfaceNormals": 1 << 7, "MultiplyAlphaByVertexAlpha": 1 << 8, "DisableFrostShader": 1 << 9, "DisableSnowShader": 1 << 10,
        "DisableWetnessShader": 1 << 11, "EnableFrostShaderGlitter": 1 << 12, "LegacyTranslucency": 1 << 13, "FoliageTranslucency": 1 << 14}


def block_bytes(v):
    return bytes.fromhex(v["data"]["bytes"]) if isinstance(v["data"], dict) else bytes(v["data"])


def pbr_flags(v):
    return struct.unpack_from("<I", block_bytes(v), 0xf0)[0]


def mip_sizes(width, height, levels, block):
    return [((max(1, width >> k) + 3) // 4) * ((max(1, height >> k) + 3) // 4) * block for k in range(levels)]


def expected_ranges(sizes):
    """One range per level with more than 4 KiB left to the end of the blob, each running to the end."""
    total, out, cum = sum(sizes), [], 0
    for s in sizes:
        if total - cum > 4096:
            out.append({"start": cum, "count": total - cum})
        cum += s
    return out


def check_texture(t, guid, index, where):
    """Problems of one RenderStreamedTexture in a material."""
    bad = []
    if t["format"] not in BLOCK_BYTES:
        return [f"{where}: format {t['format']}"]
    side = max(t["width"], t["height"])
    if t["levelCount"] != side.bit_length():
        bad.append(f"{where}: {t['levelCount']} levels for {side}: not a full chain")
    sizes = mip_sizes(t["width"], t["height"], t["levelCount"], BLOCK_BYTES[t["format"]])
    content, tail = t["content"], t["mipTailContent"]
    if content["hash"]["size"] != sum(sizes):
        bad.append(f"{where}: the blob is {content['hash']['size']} bytes, {sum(sizes)} expected")
    ranges = t["mipChainContentRanges"]
    if ranges != expected_ranges(sizes):
        bad.append(f"{where}: mip ranges {ranges}")
    if len(ranges) > MAX_MIP_RANGES:
        bad.append(f"{where}: {len(ranges)} mip ranges: the game aborts above {MAX_MIP_RANGES}")
    if tail["hash"]["size"] != sum(sizes[len(ranges):]):
        bad.append(f"{where}: the mip tail is {tail['hash']['size']} bytes, {sum(sizes[len(ranges):])} expected")
    if not ranges and tail["hash"] != content["hash"]:
        bad.append(f"{where}: without ranges the tail is the chain")
    if content["category"]["value"] != CHAIN_CATEGORY or content["bundleId"] != int(guid[:8], 16) or content["sortKey"] != index:
        bad.append(f"{where}: content reference {content['category']['value']}, {content['bundleId']}, {content['sortKey']}")
    if tail["category"]["value"] != TAIL_CATEGORY or tail["bundleId"] != 0 or tail["sortKey"] != tail["hash"]["hash2"]:
        bad.append(f"{where}: mip tail reference {tail['category']['value']}, {tail['bundleId']}, {tail['sortKey']}")
    if not t["debugName"]:
        bad.append(f"{where}: no name")
    return bad


def check_material(guid, v, strict=False):
    """Problems of one decoded RenderMaterialResource, as a list of strings. Empty: it passes."""
    bad = []
    if v["effectId"] not in BLOCKS:
        return [f"effect {v['effectId']}: no block type"]
    signature, size = BLOCKS[v["effectId"]]
    data = block_bytes(v)
    if v["dataTypeSignature"]["value"] != signature:
        bad.append(f"signature {v['dataTypeSignature']['value']:#x} on effect {v['effectId']}: the loader refuses it")
    if len(data) != size:
        bad.append(f"its block is {len(data)} bytes, {size} expected")
    pbr = v["effectId"] == "Pbr"
    offsets = []
    for i, image in enumerate(v["images"]):
        o = image["dataOffset"]
        offsets.append(o)
        where = f"images[{i}] at +{o:#x}"
        if o + 4 > len(data) or o % 4:
            bad.append(f"{where}: outside the block")
            continue
        if pbr and o not in PBR_TEXTURES:
            bad.append(f"{where}: no texture slot of the block")
        if struct.unpack_from("<I", data, o)[0] != 0:
            bad.append(f"{where}: the slot holds a value: the loader writes a handle there")
        bad += check_texture(image["texture"], guid, i, where)
    if len(set(offsets)) != len(offsets):
        bad.append("two images in one slot")
    seen = set()
    for i, f in enumerate(v["textureFeedbacks"]):
        where = f"textureFeedbacks[{i}]"
        if pbr and f["dataOffset"] not in PBR_FEEDBACKS:
            bad.append(f"{where}: +{f['dataOffset']:#x} is no feedback slot of the block")
        if f["dataOffset"] + 4 > len(data) or struct.unpack_from("<I", data, f["dataOffset"])[0] != 0:
            bad.append(f"{where}: the slot holds a value")
        ix = f["renderMaterialImageIndices"]
        if len(ix) > MAX_FEEDBACK_IMAGES:
            bad.append(f"{where}: {len(ix)} images: the loader aborts above {MAX_FEEDBACK_IMAGES}")
        if any(x >= len(v["images"]) for x in ix):
            bad.append(f"{where}: names an image that isn't there")
        if seen & set(ix):
            bad.append(f"{where}: an image is in two lists")
        seen |= set(ix)
    if pbr:
        for slot, name in ((ALBEDO, "albedo"), (NORMAL, "normal"), (PARAMS, "params")):
            if slot not in offsets:
                bad.append(f"no {name} map: the G-buffer shader reads it unconditionally")
        if not v["textureFeedbacks"]:
            bad.append("no feedback: its textures would never stream past the mip tail")
        flags = pbr_flags(v)
        if ("CanDissolve" in v["flags"]) != bool(flags & FLAG["EnableDissolve"]):
            bad.append("CanDissolve and EnableDissolve disagree")
        if ("HashedAlpha" in v["flags"]) != bool(flags & FLAG["EnableHashedAlpha"]):
            bad.append("HashedAlpha and EnableHashedAlpha disagree")
        if "AlphaTested" in v["flags"] and not flags & FLAG["SampleOpacity"]:
            bad.append("AlphaTested without SampleOpacity")
        if bool(flags & FLAG["FlipBackfaceNormals"]) and "DoubleSided" not in v["flags"]:
            bad.append("FlipBackfaceNormals on a one-sided material")
        if struct.unpack_from("<I", data, TINT_BITS)[0] != sum(1 << i for i, o in enumerate(TINT_MASKS) if o in offsets):
            bad.append("the tint bits and the tint masks disagree")
        layer_params = struct.unpack_from("<I", data, 0)[0]
        if layer_params & 1:
            for slot, name in ((ALBEDO1, "layer 1 albedo"), (NORMAL1, "layer 1 normal"), (PARAMS1, "layer 1 params")):
                if slot not in offsets:
                    bad.append(f"no {name} map: the G-buffer shader reads it unconditionally on two-layer materials")
            if (layer_params >> 1) & 1 and BLEND not in offsets:
                bad.append("blend map mode set without a blendMap at +0x04")
            if struct.unpack_from("<I", data, TINT_BITS1)[0] != sum(1 << i for i, o in enumerate(TINT_MASKS1) if o in offsets):
                bad.append("layer 1 tint bits and tint masks disagree")
            fb_offsets = {f["dataOffset"] for f in v["textureFeedbacks"]}
            if FB_LAYER1 not in fb_offsets:
                bad.append("two-layer material without layer 1 feedback at +0x68")
        if OVERLAY_AO in offsets and OVERLAY_NORMAL not in offsets:
            bad.append("overlayAoMap without overlayNormalMap: the shader skips overlayAoMap when overlayNormalMap is 0")
        strength = struct.unpack_from("<f", data, 0xa0)[0]
        if ("Translucent" in v["flags"]) != (strength > 0):
            bad.append("Translucent and translucencyStrength disagree")
    if strict:
        bad += _check_kiln(v, data)
    return bad


def _check_kiln(v, data):
    """What kiln-vfxcook promises beyond the game's own rules."""
    bad = []
    if v["effectId"] != "Pbr":
        return ["not on the Pbr effect"]
    layer_params = struct.unpack_from("<I", data, 0)[0]
    two_layers = bool(layer_params & 1)
    blend_map = two_layers and bool((layer_params >> 1) & 1)
    if layer_params not in (0, 1, 3, 5, 9, 13):
        bad.append(f"unexpected layerParameters {layer_params:#x}")
    for i in v["images"]:
        t = i["texture"]
        if t["width"] & (t["width"] - 1) or t["height"] & (t["height"] - 1):
            bad.append(f"+{i['dataOffset']:#x}: {t['width']}x{t['height']} is not a power of two")
    formats = {i["dataOffset"]: i["texture"]["format"] for i in v["images"]}
    has_overlay = OVERLAY_NORMAL in formats
    expected_fbs = [(FB_LAYER0, [i for i, x in enumerate(v["images"]) if x["dataOffset"] in LAYER0_SLOTS][:MAX_FEEDBACK_IMAGES])]
    # the shader's own pictures (since 1.1.1) lie in four of the second layer's places, the first in the first
    pictures = [] if two_layers else [o for o in PICTURES if o in formats]
    if pictures != list(PICTURES[:len(pictures)]):
        bad.append(f"pictures in {[hex(o) for o in pictures]}: one before the last is missing")
    if two_layers or pictures:
        expected_fbs.append((FB_LAYER1, [i for i, x in enumerate(v["images"]) if x["dataOffset"] in LAYER1_SLOTS][:MAX_FEEDBACK_IMAGES]))
    if blend_map:
        expected_fbs.append((FB_BLEND, [i for i, x in enumerate(v["images"]) if x["dataOffset"] == BLEND]))
    if has_overlay:
        expected_fbs.append((FB_OVERLAY, [i for i, x in enumerate(v["images"]) if x["dataOffset"] in OVERLAY_SLOTS]))
    actual_fbs = [(f["dataOffset"], f["renderMaterialImageIndices"]) for f in v["textureFeedbacks"]]
    if actual_fbs != expected_fbs:
        bad.append(f"feedback lists {actual_fbs} do not match expected {expected_fbs}")
    if formats.get(ALBEDO) != "BC7_srgb_block":
        bad.append(f"albedo is {formats.get(ALBEDO)}")
    if formats.get(NORMAL) != "BC5_unorm_block":
        bad.append(f"normal is {formats.get(NORMAL)}")
    if formats.get(PARAMS) not in ("BC1_RGB_unorm_block", "BC7_unorm_block"):
        bad.append(f"params is {formats.get(PARAMS)}")
    if EMISSIVE in formats and [i["dataOffset"] for i in v["images"]][0] != EMISSIVE:
        bad.append("the emissive map isn't first")
    if two_layers:
        if formats.get(ALBEDO1) != "BC7_srgb_block":
            bad.append(f"layer 1 albedo is {formats.get(ALBEDO1)}")
        if formats.get(NORMAL1) != "BC5_unorm_block":
            bad.append(f"layer 1 normal is {formats.get(NORMAL1)}")
        if formats.get(PARAMS1) not in ("BC1_RGB_unorm_block", "BC7_unorm_block"):
            bad.append(f"layer 1 params is {formats.get(PARAMS1)}")
        hr = struct.unpack_from("<f", data, HEIGHT_BLENDING_RANGE1)[0]
        if not math.isfinite(hr) or hr <= 0:
            bad.append(f"heightBlendingRange[1] {hr}: must be finite and above 0")
    else:
        for o in LAYER1_SLOTS | {BLEND}:
            if o in formats and o not in pictures:
                bad.append(f"single-layer material carries slot +{o:#x}")
        for o in pictures:
            if formats[o] not in ("BC7_srgb_block", "BC7_unorm_block"):
                bad.append(f"the picture at +{o:#x} is {formats[o]}")
    if blend_map and formats.get(BLEND) != "BC4_unorm_block":
        bad.append(f"blend map is {formats.get(BLEND)}")
    if not blend_map and BLEND in formats:
        bad.append("blend map present without blend-map mode")
    if two_layers and EMISSIVE1 in formats and formats[EMISSIVE1] != "BC7_srgb_block":
        bad.append(f"layer 1 emissive is {formats[EMISSIVE1]}")
    for o in (*TINT_MASKS, *TINT_MASKS1):
        if formats.get(o, "BC4_unorm_block") != "BC4_unorm_block":
            bad.append(f"the tint mask at +{o:#x} is {formats[o]}")
    for o, name in ((HEIGHT, "height"), (HEIGHT1, "layer 1 height"), (OVERLAY_AO, "overlay AO"), (TRANSLUCENCY, "the subsurface map")):
        if formats.get(o, "BC4_unorm_block") != "BC4_unorm_block":
            bad.append(f"{name} is {formats[o]}")
    if formats.get(OVERLAY_NORMAL, "BC5_unorm_block") != "BC5_unorm_block":
        bad.append(f"overlay normal is {formats[OVERLAY_NORMAL]}")
    ov_swz = struct.unpack_from("<I", data, OVERLAY_SWIZZLE)[0]
    if has_overlay and ov_swz not in (0, 1, 2, 3, 255):
        bad.append(f"overlay vertex channel swizzle {ov_swz}")
    if not has_overlay and ov_swz != 0:
        bad.append(f"overlay swizzle {ov_swz} without overlay maps")
    for o, name in ((ANISOTROPY, "the direction map"), (ANISOTROPY1, "layer 1 direction map")):
        if formats.get(o, "BC7_unorm_block") != "BC7_unorm_block":
            bad.append(f"{name} is {formats[o]}")
    s0 = struct.unpack_from("<f", data, ANISOTROPY_STRENGTH)[0]
    s1 = struct.unpack_from("<f", data, ANISOTROPY_STRENGTH1)[0]
    has_a0, has_a1 = ANISOTROPY in formats, ANISOTROPY1 in formats
    if bool(pbr_flags(v) & FLAG["EnableAnisotropicSpecular"]) != (has_a0 or has_a1) or has_a0 != (s0 > 0) or has_a1 != (s1 > 0):
        bad.append("the anisotropy flag, its map and its strength disagree")
    if not (0 <= s0 <= 1 and 0 <= s1 <= 1):
        bad.append(f"anisotropy strength ({s0}, {s1}): the G-buffer holds 0..1")
    order = [i["dataOffset"] for i in v["images"]]
    canonical = (EMISSIVE, ALBEDO, NORMAL, PARAMS, HEIGHT, EMISSIVE1, ALBEDO1, NORMAL1, PARAMS1, HEIGHT1, BLEND,
                 *TINT_MASKS, *TINT_MASKS1, ANISOTROPY, ANISOTROPY1, OVERLAY_NORMAL, OVERLAY_AO, TRANSLUCENCY)
    if order != [o for o in canonical if o in order]:
        bad.append("the images aren't in the order of the game's own")
    return bad
