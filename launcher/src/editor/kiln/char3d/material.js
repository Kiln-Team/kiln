// SPDX-License-Identifier: MIT
// The character material: three.js's physical material with the game's G-buffer rules (maths.js, study 3.6) put into its
// fragment shader. Every patch checks that its anchor is in three's shader, so a three.js update that moves one fails
// loudly (unit/char3d-material.test.ts) instead of drawing without it.
import * as THREE from 'three';
import { materialFlags, gradientSlot } from './format.js';
import { reflectanceToSpecularIntensity } from './maths.js';

/** The debug outputs (written linear, before lighting): the seam check on the PC uses them ("Waiting for the PC"). */
export const DEBUG_MODES = { albedo: 1, normal: 2, tint: 3, params: 4, uv: 5, alpha: 6, vnormal: 7, nmap: 8 };  // vnormal: the skinned vertex normal; nmap: the map's own

/** Replaces `anchor` in `src`, or throws (three moved a chunk). */
export function patch(src, anchor, by, what = anchor) {
  if (!src.includes(anchor)) throw new Error(`character material: three.js has no "${what}" to patch (update material.js for this three.js)`);
  return src.replace(anchor, by);
}

/** The uniforms every character material of one view shares: the creator's colours and the hair and beard gradients. A
 *  colour pick changes these values and draws one frame; no material is rebuilt. */
export function sharedUniforms() {
  return {
    kTintColor0: { value: new THREE.Vector3(1, 1, 1) },  // skin (RenderInstanceData +96)
    kTintColor1: { value: new THREE.Vector3(1, 1, 1) },  // eyebrows (+100)
    kTintColor2: { value: new THREE.Vector3(1, 1, 1) },  // eyes (+104)
    kInstance: { value: new THREE.Vector3(1, 1, 1) },    // the instance colour (+32), linear; white = none
    kGradHair: { value: null }, kGradBeard: { value: null },
    kGradModeHair: { value: 0 }, kGradModeBeard: { value: 0 },  // 0 none, 1 gradient, 2 flat colour
    kFlatHair: { value: new THREE.Vector3(1, 1, 1) }, kFlatBeard: { value: new THREE.Vector3(1, 1, 1) },
    kDebug: { value: 0 },
  };
}

const HEAD = `
uniform sampler2D kParams, kTint0, kTint1, kTint2, kGrad;
uniform sampler2D kBlend, kAlbedo1, kNormal1, kParams1, kHeight0, kHeight1, kTint0_1, kTint1_1, kTint2_1, kOverlayNormal, kOverlayAo;
uniform int kTintBits, kTintBits1, kSwizzle, kGradMode, kDebug, kBlendChannel, kHasHeight0, kHasHeight1, kOverlaySwizzle;
uniform vec2 kInvScale0, kScale1, kBlendScale, kOverlayScale;
uniform vec3 kTintColor0, kTintColor1, kTintColor2, kInstance, kFlat;
uniform float kTransparency, kHeightRange1, kConstRefl0, kConstRefl1;
`;

const MAP = `#include <map_fragment>
vec3 kDebugOut = vec3( 0.0 );
#if defined( USE_COLOR_ALPHA )
	vec4 kVC = vColor;
#elif defined( USE_COLOR )
	vec4 kVC = vec4( vColor, 1.0 );
#else
	vec4 kVC = vec4( 1.0 );
#endif
vec2 kUv0 = vMapUv * kInvScale0;
vec2 kUv1 = kUv0 * kScale1;
vec2 kUvOverlay = kUv0 * kOverlayScale;
float kBlendT = 0.0;
float kOvW = kOverlaySwizzle == 0 ? kVC.x : kOverlaySwizzle == 1 ? kVC.y : kOverlaySwizzle == 2 ? kVC.z : kOverlaySwizzle == 3 ? kVC.w : 1.0;
#ifdef KILN_TINT
	vec4 kT = vec4( 0.0 );
	if ( ( kTintBits & 1 ) != 0 ) kT += vec4( kTintColor0, 1.0 ) * texture2D( kTint0, vMapUv ).r;
	if ( ( kTintBits & 2 ) != 0 ) kT += vec4( kTintColor1, 1.0 ) * texture2D( kTint1, vMapUv ).r;
	if ( ( kTintBits & 4 ) != 0 ) kT += vec4( kTintColor2, 1.0 ) * texture2D( kTint2, vMapUv ).r;
	if ( kT.w > 0.0 ) diffuseColor.rgb *= clamp( 1.0 - kT.w, 0.0, 1.0 ) + kT.rgb;
	kDebugOut = vec3( kT.w );
#endif
#ifdef KILN_LAYER2
	#ifdef KILN_BLEND_MAP
		float kRawBlend = texture2D( kBlend, kUv0 * kBlendScale ).r;
	#else
		float kRawBlend = kBlendChannel == 0 ? kVC.x : kBlendChannel == 1 ? kVC.y : kBlendChannel == 2 ? kVC.z : kVC.w;
	#endif
	kBlendT = kRawBlend;
	#ifdef KILN_HEIGHT_BLEND
		float kH0 = kHasHeight0 != 0 ? texture2D( kHeight0, vMapUv ).r : 1.0;
		float kH1 = kHasHeight1 != 0 ? texture2D( kHeight1, kUv1 ).r : 1.0;
		float kLim = 1.0 - kHeightRange1;
		float kCenter = clamp( kH0 - kH1, -kLim, kLim );
		kBlendT = smoothstep( kCenter - kHeightRange1, kCenter + kHeightRange1, 2.0 * kRawBlend - 1.0 );
	#endif
	vec3 kAlb1 = texture2D( kAlbedo1, kUv1 ).rgb;
	#ifdef KILN_TINT1
		vec4 kT1 = vec4( 0.0 );
		if ( ( kTintBits1 & 1 ) != 0 ) kT1 += vec4( kTintColor0, 1.0 ) * texture2D( kTint0_1, kUv1 ).r;
		if ( ( kTintBits1 & 2 ) != 0 ) kT1 += vec4( kTintColor1, 1.0 ) * texture2D( kTint1_1, kUv1 ).r;
		if ( ( kTintBits1 & 4 ) != 0 ) kT1 += vec4( kTintColor2, 1.0 ) * texture2D( kTint2_1, kUv1 ).r;
		if ( kT1.w > 0.0 ) kAlb1 *= clamp( 1.0 - kT1.w, 0.0, 1.0 ) + kT1.rgb;
	#endif
	diffuseColor.rgb = mix( diffuseColor.rgb, kAlb1, kBlendT );
#endif
diffuseColor.rgb *= kInstance;
`;

// the vertex colour by multiplyAlbedoVertexColorChannelSwizzle, the vertex alpha, then the gradient
const COLOR = `
if ( kSwizzle == 0 ) diffuseColor.rgb *= kVC.rgb;
else if ( kSwizzle == 1 ) diffuseColor.rgb *= kVC.x;
else if ( kSwizzle == 2 ) diffuseColor.rgb *= kVC.y;
else if ( kSwizzle == 3 ) diffuseColor.rgb *= kVC.z;
else if ( kSwizzle == 4 ) diffuseColor.rgb *= kVC.w;
#ifdef KILN_VERTEX_ALPHA
	diffuseColor.a *= kVC.w;
#endif
#ifdef KILN_GRADIENT
	if ( kGradMode == 1 ) diffuseColor.rgb = texture2D( kGrad, vec2( clamp( diffuseColor.r, 0.0, 1.0 ), 0.5 ) ).rgb;
	else if ( kGradMode == 2 ) diffuseColor.rgb *= kFlat;
#endif
if ( kDebug == 1 ) kDebugOut = diffuseColor.rgb;
if ( kDebug == 6 ) kDebugOut = vec3( diffuseColor.a );
`;

// Discard pipelines: alpha * (1 - transparency) < 0.5 drops; the hashed pass keeps 0.05 <= alpha < 0.5 at coverage 2 alpha
const ALPHA = `
#ifdef KILN_ALPHA_TEST
	if ( diffuseColor.a * ( 1.0 - kTransparency ) < 0.5 ) discard;
	diffuseColor.a = 1.0;
#endif
#ifdef KILN_HASH_BLEND
	float kA = diffuseColor.a * ( 1.0 - kTransparency );
	if ( kA >= 0.5 || kA < 0.05 ) discard;
	diffuseColor.a = 2.0 * kA;
#endif
#if !defined( KILN_ALPHA_TEST ) && !defined( KILN_HASH_BLEND )
	diffuseColor.a = 1.0;
#endif
`;

const ROUGH = `vec4 kP = vec4( 1.0 );
#ifdef KILN_PARAMS
	kP = texture2D( kParams, vMapUv );
#endif
vec4 kP1 = vec4( 0.0, 0.7, 1.0, 0.5 );
#ifdef KILN_PARAMS1
	kP1 = texture2D( kParams1, kUv1 );
	kP.xyz = mix( kP.xyz, kP1.xyz, kBlendT );
#endif
float roughnessFactor = roughness;
#if defined( KILN_PARAMS ) || defined( KILN_PARAMS1 )
	roughnessFactor *= kP.y;
#endif
if ( kDebug == 4 ) kDebugOut = kP.xyz;
if ( kDebug == 5 ) kDebugOut = vec3( fract( vMapUv ), 0.0 );
`;
const METAL = `float metalnessFactor = metalness;
#if defined( KILN_PARAMS ) || defined( KILN_PARAMS1 )
	metalnessFactor *= kP.x;
#endif
`;
// the game's normal maps are two channels: z = sqrt(1 - x^2 - y^2) (BC5 and the RGBA fallback alike)
const NORMAL_MAPS = `
if ( kDebug == 7 ) kDebugOut = normal * 0.5 + 0.5;
vec3 kVertNormal = normal;
#ifdef USE_NORMALMAP_TANGENTSPACE
	vec3 mapN = texture2D( normalMap, vNormalMapUv ).xyz * 2.0 - 1.0;
	mapN = vec3( mapN.xy, sqrt( clamp( 1.0 - dot( mapN.xy, mapN.xy ), 0.0, 1.0 ) ) );
	if ( kDebug == 8 ) kDebugOut = mapN * 0.5 + 0.5;
	mapN.xy *= normalScale;
	normal = normalize( tbn * mapN );
	#ifdef KILN_NORMAL1
		vec3 mapN1 = texture2D( kNormal1, kUv1 ).xyz * 2.0 - 1.0;
		mapN1 = vec3( mapN1.xy, sqrt( clamp( 1.0 - dot( mapN1.xy, mapN1.xy ), 0.0, 1.0 ) ) );
		mapN1.xy *= normalScale;
		normal = normalize( mix( normal, normalize( tbn * mapN1 ), kBlendT ) );
	#endif
	#ifdef KILN_OVERLAY
		vec3 ovN = texture2D( kOverlayNormal, kUvOverlay ).xyz * 2.0 - 1.0;
		ovN = vec3( ovN.xy, sqrt( clamp( 1.0 - dot( ovN.xy, ovN.xy ), 0.0, 1.0 ) ) );
		ovN.xy *= normalScale;
		vec3 kOvWorld = normalize( tbn * ovN );
		normal = normalize( mix( normal, normalize( normal + ( kOvWorld - kVertNormal ) ), kOvW ) );
	#endif
#endif
if ( kDebug == 2 ) kDebugOut = normal * 0.5 + 0.5;
`;
const AO = `#include <aomap_fragment>
#if ( defined( KILN_PARAMS ) || defined( KILN_PARAMS1 ) ) && defined( KILN_AO )
	reflectedLight.indirectDiffuse *= kP.z;
	reflectedLight.indirectSpecular *= kP.z;
#endif
#ifdef KILN_OVERLAY_AO
	float kOvAo = mix( 1.0, texture2D( kOverlayAo, kUvOverlay ).r, kOvW );
	reflectedLight.indirectDiffuse *= kOvAo;
	reflectedLight.indirectSpecular *= kOvAo;
#endif
`;
const DEBUG_OUT = `#include <dithering_fragment>
if ( kDebug != 0 ) gl_FragColor = vec4( kDebugOut, diffuseColor.a );
`;

/** The defines a material's GLSL needs (also its program cache key: materials with the same defines share a program). */
export function definesOf(desc, pass, maps) {
  const f = materialFlags(desc);
  const d = [];
  const lp = desc.layerParameters ?? 0;
  const twoLayers = (lp & 1) !== 0 && !!maps.albedo1;
  if (maps.params) d.push('KILN_PARAMS');
  if ((maps.params || (twoLayers && maps.params1)) && f.has('SampleAo')) d.push('KILN_AO');
  if ((desc.tintBits ?? 0) && (maps.tint0 || maps.tint1 || maps.tint2)) d.push('KILN_TINT');
  if (twoLayers) {
    d.push('KILN_LAYER2');
    if ((lp & 2) !== 0 && maps.blend) d.push('KILN_BLEND_MAP');
    const hr = desc.heightBlendingRange1 ?? 1.0;
    if (hr > 0 && hr < 1.0) d.push('KILN_HEIGHT_BLEND');
    if ((desc.tintBits1 ?? 0) && (maps.tint0_1 || maps.tint1_1 || maps.tint2_1)) d.push('KILN_TINT1');
    if (maps.normal1 && maps.normal) d.push('KILN_NORMAL1');
    if (maps.params1) d.push('KILN_PARAMS1');
  }
  if (maps.overlayNormal) {
    if (maps.normal) d.push('KILN_OVERLAY');
    if (maps.overlayAo) d.push('KILN_OVERLAY_AO');
  }
  if (f.has('EnableGradientMap')) d.push('KILN_GRADIENT');
  if (f.has('MultiplyAlphaByVertexAlpha')) d.push('KILN_VERTEX_ALPHA');
  const hashed = f.has('AlphaTested') && f.has('HashedAlpha');
  if (pass === 'blend') d.push('KILN_HASH_BLEND');
  else if (f.has('AlphaTested')) d.push('KILN_ALPHA_TEST');
  // a two-sided material keeps the front's normal on its back faces unless FlipBackfaceNormals (the hair cards)
  if (f.has('DoubleSided') && !f.has('FlipBackfaceNormals')) d.push('KILN_KEEP_BACK_NORMAL');
  if ((desc.constantReflectance ?? 0.5) < 0 && maps.params) d.push('KILN_PARAM_REFLECTANCE');
  return { defines: d, hashed };
}

/** The passes a material draws in: hashed hair draws its solid part, then its thin edges blended. */
export function passesOf(desc) {
  const f = materialFlags(desc);
  return f.has('AlphaTested') && f.has('HashedAlpha') ? ['opaque', 'blend'] : ['opaque'];
}

/**
 * A character material. `desc` the art's material record; `maps` {albedo, normal, params, tint0, tint1, tint2, blend,
 * albedo1, normal1, params1, height, height1, tint0_1, tint1_1, tint2_1, overlayNormal, overlayAo: Texture};
 * `shared` sharedUniforms(); `slot` the part's slot (hair and beard pick their gradient); `look` the view's tuning
 * (stage.js LOOK: the cornea's clearcoat); `tints` an item's own three colours (FORMAT.md `items[].tints`: RGB bytes,
 * used as bytes/255) for its tint layers instead of the character's. Textures are the caller's (their pool frees them).
 */
export function createMaterial(desc, { maps = {}, shared, slot = '', pass = 'opaque', look = {}, white = null, hasColor = true, tints = null }) {
  const f = materialFlags(desc);
  const { defines } = definesOf(desc, pass, maps);
  const mat = new THREE.MeshPhysicalMaterial({ roughness: 1, metalness: 1, ior: 1.5, specularIntensity: 1 });
  mat.name = `${desc.name ?? 'material'}:${pass}`;
  const [su, sv] = desc.texCoordScaling ?? [1, 1];
  const [su1, sv1] = desc.texCoordScaling1 ?? [1, 1];
  const [sbu, sbv] = desc.blendMapTexcoordScaling ?? [1, 1];
  const [sou, sov] = desc.overlayNormalMapTexCoordScaling ?? [1, 1];
  const scaled = (t) => {
    if (!t || (su === 1 && sv === 1)) return t;
    const c = t.clone();  // the same image (one upload), its own UV scale
    c.repeat.set(su, sv);
    c.userData.kilnClone = true;
    return c;
  };
  // vMapUv carries texCoordScaling to every layer-0 sample (masks and params read it), so a map always exists
  mat.map = scaled(maps.albedo ?? white);
  if (maps.normal) mat.normalMap = scaled(maps.normal);
  mat.side = f.has('DoubleSided') ? THREE.DoubleSide : THREE.FrontSide;
  if (f.has('EnableAnisotropicSpecular') && desc.anisotropyStrength > 0 && look.anisotropy !== false) mat.anisotropy = desc.anisotropyStrength;
  const r0 = desc.constantReflectance ?? 0.5;
  const r1 = desc.constantReflectance1 ?? 0.5;
  if (r0 >= 0) mat.specularIntensity = reflectanceToSpecularIntensity(r0);
  // vertex colours only where the geometry has them (else WebGL's default attribute, black, would multiply the albedo)
  const swz = desc.multiplyAlbedoVertexColorChannelSwizzle ?? 255;
  const lp = desc.layerParameters ?? 0;
  const blendVc = (lp & 1) !== 0 && (lp & 2) === 0 && !!maps.albedo1;
  const ovSwz = desc.overlayNormalMapVertexColorChannelSwizzle ?? 255;
  const overlayVc = !!maps.overlayNormal && ovSwz <= 3;
  mat.vertexColors = hasColor && (swz <= 4 || f.has('MultiplyAlphaByVertexAlpha') || blendVc || overlayVc);
  // the cornea: the eyes' material (iris tint, bit 4) gets a clear wet layer over the iris (study 4.3: no cornea yet)
  if (((desc.tintBits ?? 0) & 4) && maps.tint2 && look.cornea?.strength > 0) {
    mat.clearcoat = look.cornea.strength;
    mat.clearcoatRoughness = look.cornea.roughness ?? 0.05;
    mat.clearcoatMap = maps.tint2;
  }
  if (pass === 'blend') { mat.transparent = true; mat.depthWrite = false; }
  const own = {
    kParams: { value: maps.params ? scaled(maps.params) : null },
    kTint0: { value: maps.tint0 ?? null }, kTint1: { value: maps.tint1 ?? null }, kTint2: { value: maps.tint2 ?? null },
    kBlend: { value: maps.blend ?? null },
    kAlbedo1: { value: maps.albedo1 ?? null },
    kNormal1: { value: maps.normal1 ?? null },
    kParams1: { value: maps.params1 ?? null },
    kHeight0: { value: maps.height ?? null },
    kHeight1: { value: maps.height1 ?? null },
    kTint0_1: { value: maps.tint0_1 ?? null }, kTint1_1: { value: maps.tint1_1 ?? null }, kTint2_1: { value: maps.tint2_1 ?? null },
    kOverlayNormal: { value: maps.overlayNormal ?? null },
    kOverlayAo: { value: maps.overlayAo ?? null },
    kTintBits: { value: desc.tintBits ?? 0 },
    kTintBits1: { value: desc.tintBits1 ?? 0 },
    kSwizzle: { value: hasColor ? swz : 255 },
    kBlendChannel: { value: (lp >>> 2) & 3 },
    kHasHeight0: { value: maps.height ? 1 : 0 },
    kHasHeight1: { value: maps.height1 ? 1 : 0 },
    kOverlaySwizzle: { value: hasColor ? ovSwz : 255 },
    kInvScale0: { value: new THREE.Vector2(su ? 1 / su : 1, sv ? 1 / sv : 1) },
    kScale1: { value: new THREE.Vector2(su1, sv1) },
    kBlendScale: { value: new THREE.Vector2(sbu, sbv) },
    kOverlayScale: { value: new THREE.Vector2(sou, sov) },
    kHeightRange1: { value: desc.heightBlendingRange1 ?? 1.0 },
    kConstRefl0: { value: r0 },
    kConstRefl1: { value: r1 },
    // The game's per-material transparency (alpha · (1 − t) in its discard/blend test). Format 1
    // does not carry it, so it stays 0 until the art adds the field.
    kTransparency: { value: 0 },
  };
  const g = gradientSlot(slot);
  const itemTint = (i) => ({ value: new THREE.Vector3(...[0, 1, 2].map((k) => (tints[i]?.[k] ?? 255) / 255)) });
  const uniforms = {
    ...own,
    ...(tints ? { kTintColor0: itemTint(0), kTintColor1: itemTint(1), kTintColor2: itemTint(2) }
      : { kTintColor0: shared.kTintColor0, kTintColor1: shared.kTintColor1, kTintColor2: shared.kTintColor2 }),
    kInstance: shared.kInstance,
    kGrad: g === 'beard' ? shared.kGradBeard : shared.kGradHair,
    kGradMode: g === 'beard' ? shared.kGradModeBeard : shared.kGradModeHair,
    kFlat: g === 'beard' ? shared.kFlatBeard : shared.kFlatHair,
    kDebug: shared.kDebug,
  };
  mat.userData.kiln = { uniforms, defines, pass, slot };
  mat.onBeforeCompile = (sh) => { patchShader(sh, defines, uniforms); };
  const key = defines.join(',') + `|${mat.vertexColors ? 'vc' : ''}`;
  mat.customProgramCacheKey = () => key;
  return mat;
}

/** The fragment-shader patches (exported for the shader test: it compiles them against this three.js). */
export function patchShader(sh, defines, uniforms) {
  Object.assign(sh.uniforms, uniforms);
  let fs = defines.map((x) => `#define ${x}\n`).join('') + HEAD + sh.fragmentShader;
  fs = patch(fs, '#include <map_fragment>', MAP);
  fs = patch(fs, '#include <color_fragment>', COLOR);
  fs = patch(fs, '#include <alphatest_fragment>', ALPHA);
  fs = patch(fs, '#include <roughnessmap_fragment>', ROUGH);
  fs = patch(fs, '#include <metalnessmap_fragment>', METAL);
  let begin = THREE.ShaderChunk.normal_fragment_begin;
  begin = patch(begin, 'float faceDirection = gl_FrontFacing ? 1.0 : - 1.0;',
    '#ifdef KILN_KEEP_BACK_NORMAL\n\tfloat faceDirection = 1.0;\n#else\n\tfloat faceDirection = gl_FrontFacing ? 1.0 : - 1.0;\n#endif', 'faceDirection');
  fs = patch(fs, '#include <normal_fragment_begin>', begin);
  fs = patch(fs, '#include <normal_fragment_maps>', NORMAL_MAPS);
  let phys = THREE.ShaderChunk.lights_physical_fragment;
  phys = patch(phys, 'float specularIntensityFactor = specularIntensity;',
    'float specularIntensityFactor = specularIntensity;\n#ifdef KILN_LAYER2\n\tfloat kR0 = kConstRefl0 >= 0.0 ? kConstRefl0 : kP.w;\n\tfloat kR1 = kConstRefl1 >= 0.0 ? kConstRefl1 : kP1.w;\n\tfloat kRM = mix( kR0, kR1, kBlendT );\n\tspecularIntensityFactor = 4.0 * kRM * kRM;\n#elif defined( KILN_PARAM_REFLECTANCE )\n\tspecularIntensityFactor *= 4.0 * kP.w * kP.w;\n#endif', 'specularIntensityFactor');
  fs = patch(fs, '#include <lights_physical_fragment>', phys);
  fs = patch(fs, '#include <aomap_fragment>', AO);
  fs = patch(fs, '#include <dithering_fragment>', DEBUG_OUT);
  sh.fragmentShader = fs;
}

/** Frees a material and the UV-scaled copies of textures it made (the textures themselves belong to the caller's pool). */
export function disposeMaterial(mat) {
  for (const t of [mat.map, mat.normalMap, mat.userData.kiln?.uniforms.kParams.value]) if (t?.userData?.kilnClone) t.dispose();
  mat.dispose();
}
