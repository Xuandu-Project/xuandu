#pragma once

namespace xuandu::shaders {

inline constexpr const char* kVertexShaderSrc = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;

uniform vec2 uViewportSize;
uniform vec4 uQuadRect;
uniform vec4 uTexCoordRect;
uniform vec2 uTileOrigin;
uniform vec2 uTileSize;

out vec2 vUv;
out vec2 vImgPos;

void main() {
  vec2 pos = uQuadRect.xy + aPos * uQuadRect.zw;
  vec2 ndc;
  ndc.x = (pos.x / max(uViewportSize.x, 1.0)) * 2.0 - 1.0;
  ndc.y = 1.0 - (pos.y / max(uViewportSize.y, 1.0)) * 2.0;
  gl_Position = vec4(ndc, 0.0, 1.0);
  vUv = mix(uTexCoordRect.xy, uTexCoordRect.zw, aPos);
  vImgPos = uTileOrigin + aPos * uTileSize;
}
)GLSL";

inline constexpr const char* kFragmentShaderSrc = R"GLSL(
#version 330 core
in vec2 vUv;
in vec2 vImgPos;

uniform sampler2D uTex;
uniform sampler3D uAdjustmentLut;
uniform int uUseAdjustmentLut;
uniform sampler3D uDisplayLut;
uniform int uUseDisplayLut;
uniform vec2 uTexSize;
uniform vec2 uImageSize;
uniform vec4 uColor;
uniform float uScale;
uniform float uDpr;
uniform int uMode;
uniform int uUsePixelated;
uniform int uShowPixelGrid;
uniform float uMaxLod;
uniform vec2 uSelOffsetUv;
uniform vec2 uSelStepUv;
uniform float uAntsPhase;
uniform int uSelUseMatrix;
uniform mat3 uSelInvMatrix;
uniform vec2 uSelMaskOrigin;
uniform vec2 uSelMaskSize;
uniform vec2 uSelStepImg;
uniform float uSelWSign;
uniform vec4 uSelSrcBounds;

out vec4 fragColor;

bool sampleSelectionHomography(vec2 imgPos) {
  vec3 h = uSelInvMatrix * vec3(imgPos, 1.0);
  if (h.z * uSelWSign <= 1e-5) {
    return false;
  }
  vec2 srcImg = h.xy / h.z;
  if (srcImg.x < uSelSrcBounds.x || srcImg.y < uSelSrcBounds.y ||
      srcImg.x > uSelSrcBounds.z || srcImg.y > uSelSrcBounds.w) {
    return false;
  }
  vec2 uv = (srcImg - uSelMaskOrigin) / uSelMaskSize;
  return (uv.x >= 0.0 && uv.y >= 0.0 && uv.x < 1.0 && uv.y < 1.0) &&
         (texture(uTex, uv).r >= 0.498);
}

vec4 sampleCatmullRom9Tap(sampler2D tex, vec2 uv, float lod) {
  vec2 levelSize = max(vec2(1.0), uTexSize / exp2(lod));
  vec2 invLevelSize = 1.0 / levelSize;

  vec2 samplePos = uv * levelSize;
  vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
  vec2 f = samplePos - texPos1;

  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);

  vec2 w12 = w1 + w2;
  vec2 offset12 = w2 / max(w12, vec2(1e-5));

  vec2 tc0 = (texPos1 - 1.0) * invLevelSize;
  vec2 tc12 = (texPos1 + offset12) * invLevelSize;
  vec2 tc3 = (texPos1 + 2.0) * invLevelSize;

  vec4 result = vec4(0.0);
  result += textureLod(tex, vec2(tc0.x,  tc0.y),  lod) * (w0.x  * w0.y);
  result += textureLod(tex, vec2(tc12.x, tc0.y),  lod) * (w12.x * w0.y);
  result += textureLod(tex, vec2(tc3.x,  tc0.y),  lod) * (w3.x  * w0.y);

  result += textureLod(tex, vec2(tc0.x,  tc12.y), lod) * (w0.x  * w12.y);
  result += textureLod(tex, vec2(tc12.x, tc12.y), lod) * (w12.x * w12.y);
  result += textureLod(tex, vec2(tc3.x,  tc12.y), lod) * (w3.x  * w12.y);

  result += textureLod(tex, vec2(tc0.x,  tc3.y),  lod) * (w0.x  * w3.y);
  result += textureLod(tex, vec2(tc12.x, tc3.y),  lod) * (w12.x * w3.y);
  result += textureLod(tex, vec2(tc3.x,  tc3.y),  lod) * (w3.x  * w3.y);

  float a = clamp(result.a, 0.0, 1.0);
  vec3 rgb = clamp(result.rgb, vec3(0.0), vec3(a));
  return vec4(rgb, a);
}

void main() {
  if (uMode == 0) {
    fragColor = uColor;
    return;
  }

  if (uMode == 1) {
    float cellPx = max(1.0, 8.0 * uDpr);
    ivec2 cell = ivec2(floor(gl_FragCoord.xy / cellPx));
    bool light = ((cell.x + cell.y) & 1) == 0;
    float v = light ? (53.0 / 255.0) : (37.0 / 255.0);
    fragColor = vec4(v, v, v, 1.0);
    return;
  }

  if (uMode == 3) {
    float physStep = uScale * uDpr;
    vec2 fracImg = fract(vImgPos);
    bool onGridX = (vImgPos.x > 0.5 && vImgPos.x < uImageSize.x - 0.5) && (fracImg.x * physStep < 1.0);
    bool onGridY = (vImgPos.y > 0.5 && vImgPos.y < uImageSize.y - 0.5) && (fracImg.y * physStep < 1.0);
    if (onGridX || onGridY) {
      const float ga = 36.0 / 255.0;
      fragColor = vec4(ga, ga, ga, ga);
    } else {
      fragColor = vec4(0.0);
    }
    return;
  }

  if (uMode == 4) {
    if (uSelUseMatrix != 0) {
      bool c = sampleSelectionHomography(vImgPos);
      if (!c) {
        discard;
      }
      bool l = sampleSelectionHomography(vImgPos - vec2(uSelStepImg.x, 0.0));
      bool r = sampleSelectionHomography(vImgPos + vec2(uSelStepImg.x, 0.0));
      bool u = sampleSelectionHomography(vImgPos - vec2(0.0, uSelStepImg.y));
      bool d = sampleSelectionHomography(vImgPos + vec2(0.0, uSelStepImg.y));
      if (l && r && u && d) {
        discard;
      }
    } else {
      vec2 uv = vUv + uSelOffsetUv;
      bool c = (uv.x >= 0.0 && uv.y >= 0.0 && uv.x < 1.0 && uv.y < 1.0) &&
               (texture(uTex, uv).r >= 0.498);
      if (!c) {
        discard;
      }
      vec2 uvL = vec2(uv.x - uSelStepUv.x, uv.y);
      vec2 uvR = vec2(uv.x + uSelStepUv.x, uv.y);
      vec2 uvU = vec2(uv.x, uv.y - uSelStepUv.y);
      vec2 uvD = vec2(uv.x, uv.y + uSelStepUv.y);
      bool l = (uvL.x >= 0.0 && uvL.y >= 0.0 && uvL.x < 1.0 && uvL.y < 1.0) &&
               (texture(uTex, uvL).r >= 0.498);
      bool r = (uvR.x >= 0.0 && uvR.y >= 0.0 && uvR.x < 1.0 && uvR.y < 1.0) &&
               (texture(uTex, uvR).r >= 0.498);
      bool u = (uvU.x >= 0.0 && uvU.y >= 0.0 && uvU.x < 1.0 && uvU.y < 1.0) &&
               (texture(uTex, uvU).r >= 0.498);
      bool d = (uvD.x >= 0.0 && uvD.y >= 0.0 && uvD.x < 1.0 && uvD.y < 1.0) &&
               (texture(uTex, uvD).r >= 0.498);
      if (l && r && u && d) {
        discard;
      }
    }
    int stripe = int(floor((gl_FragCoord.x + gl_FragCoord.y) / max(1.0, uDpr) + uAntsPhase)) & 7;
    float v = (stripe < 4) ? 1.0 : 0.0;
    fragColor = vec4(v, v, v, 1.0);
    return;
  }

  vec4 color;
  if (uUsePixelated != 0) {
    ivec2 tc = clamp(ivec2(floor(vUv * uTexSize)), ivec2(0), ivec2(uTexSize) - ivec2(1));
    color = texelFetch(uTex, tc, 0);
  } else {
    float texelsPerPhysPx = 1.0 / max(uScale * uDpr, 1e-4);
    float lod = clamp(log2(max(texelsPerPhysPx, 1.0)) - 0.5, 0.0, uMaxLod);
    color = sampleCatmullRom9Tap(uTex, vUv, lod);
  }

  if (uShowPixelGrid != 0) {
    float physStep = uScale * uDpr;
    vec2 fracImg = fract(vImgPos);
    bool onGridX = (vImgPos.x > 0.5 && vImgPos.x < uImageSize.x - 0.5) && (fracImg.x * physStep < 1.0);
    bool onGridY = (vImgPos.y > 0.5 && vImgPos.y < uImageSize.y - 0.5) && (fracImg.y * physStep < 1.0);
    if (onGridX || onGridY) {
      const float ga = 36.0 / 255.0;
      color = vec4(vec3(ga) + color.rgb * (1.0 - ga), ga + color.a * (1.0 - ga));
    }
  }

  // Optional non-destructive manual color calibration 3D LUT (Brightness/Contrast, Curves, Hue/Sat, Selective Color)
  if (uUseAdjustmentLut != 0 && color.a > 1e-4) {
    vec3 straight = clamp(color.rgb / color.a, 0.0, 1.0);
    vec3 lutCoord = straight * (32.0 / 33.0) + (0.5 / 33.0);
    vec3 mapped = texture(uAdjustmentLut, lutCoord).rgb;
    color.rgb = mapped * color.a;
  }

  // Optional Working sRGB -> System Monitor ICC 3D LUT (matches Photoshop Display Color Management)
  if (uUseDisplayLut != 0 && color.a > 1e-4) {
    vec3 straight = clamp(color.rgb / color.a, 0.0, 1.0);
    vec3 lutCoord = straight * (32.0 / 33.0) + (0.5 / 33.0);
    vec3 mapped = texture(uDisplayLut, lutCoord).rgb;
    color.rgb = mapped * color.a;
  }

  fragColor = color;
}
)GLSL";

}  // namespace xuandu::shaders
