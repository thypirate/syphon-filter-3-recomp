// Contrast-adaptive sharpening (after AMD FidelityFX CAS, simplified), mild local contrast against a
// quarter-size blur, and mild saturation; mixed in only where the mask says a 3D primitive was drawn last.
uniform float u_sharp;    // 0 = off .. 1 = strongest
uniform float u_clarity;  // local-contrast gain, 0 = none
uniform float u_sat;      // added saturation, 0 = none
vec3 px(ivec2 p) {
    ivec2 lim = textureSize(u_tex, 0) - 1;
    return texelFetch(u_tex, clamp(p, ivec2(0), lim), 0).rgb;
}
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy) - u_org;
    vec3 c = px(p);
    float m = texelFetch(u_mask, clamp(p, ivec2(0), textureSize(u_mask, 0) - 1), 0).r;
    vec3 n = px(p + ivec2(0, 1)), s = px(p - ivec2(0, 1)), e = px(p + ivec2(1, 0)), w = px(p - ivec2(1, 0));
    vec3 mn = min(c, min(min(n, s), min(e, w)));
    vec3 mx = max(c, max(max(n, s), max(e, w)));
    vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
    // AMD's CAS never goes below a 1/8 lobe (-1/mix(8, 5, sharp)); here the lobe grows from 0, so u_sharp 0 is
    // really off. Even the minimum lobe made small, far textures shimmer (a distant face's eyes and mouth).
    vec3 wgt = amp * (-0.2 * clamp(u_sharp, 0.0, 1.0));
    vec3 r = clamp((c + (n + s + e + w) * wgt) / (1.0 + 4.0 * wgt), 0.0, 1.0);
    // Clarity: push luminance away from its blurred surroundings, strongest in mid-tones so blacks and
    // highlights are not crushed or clipped.
    float l = luma(r);
    float lb = luma(texture(u_blur, v_uv).rgb);
    float mid = 1.0 - abs(2.0 * l - 1.0);
    r = clamp(r + (l - lb) * u_clarity * mid, 0.0, 1.0);
    l = luma(r);
    r = clamp(mix(vec3(l), r, 1.0 + u_sat), 0.0, 1.0);
    o = vec4(mix(c, r, m), 1.0);
}
