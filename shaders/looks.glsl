// SF3 colour presets (vivid.pfx, cinematic.pfx, crisp.pfx): polish.glsl's sharpening, clarity and saturation,
// plus vibrance, a luma tone curve and split toning. Every unset uniform is 0, which leaves its step out.
// Like polish, the result is mixed in only where mask3d says a 3D surface is on top, so the HUD,
// menus, text and movies keep the game's exact pixels.
uniform float u_sharp;     // contrast-adaptive sharpening, 0 = off .. 1 = strongest
uniform float u_clarity;   // local-contrast gain against the quarter-size blur, 0 = none
uniform float u_sat;       // added saturation (all colours), 0 = none
uniform float u_vibrance;  // added saturation for muted colours only (skin and neon are left alone), 0 = none
uniform float u_contrast;  // S-curve on luma around u_pivot: >0 darker below it, brighter above, 0 = none
uniform float u_pivot;     // the luma the S-curve keeps (0 = 0.5); SF3 is a dark game, so presets use ~0.2
uniform vec3 u_shadows;    // colour added to dark tones (fades out by mid-grey), e.g. a slight blue
uniform vec3 u_highlights; // colour added to bright tones (fades in from mid-grey), e.g. a slight amber
vec3 px(ivec2 p) {
    ivec2 lim = textureSize(u_tex, 0) - 1;
    return texelFetch(u_tex, clamp(p, ivec2(0), lim), 0).rgb;
}
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
// S-curve through (0,0), (p,p), (1,1) with slope 1+k at p: quadratic toe below, quadratic shoulder above.
float scurve(float l, float p, float k) {
    if (l < p) { float t = l / p; return p * mix(t, t * t, k); }
    float t = (l - p) / (1.0 - p);
    return p + (1.0 - p) * mix(t, 1.0 - (1.0 - t) * (1.0 - t), k);
}
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy) - u_org;
    vec3 c = px(p);
    float m = texelFetch(u_mask, clamp(p, ivec2(0), textureSize(u_mask, 0) - 1), 0).r;
    // Sharpening and clarity exactly as polish.glsl.
    vec3 n = px(p + ivec2(0, 1)), s = px(p - ivec2(0, 1)), e = px(p + ivec2(1, 0)), w = px(p - ivec2(1, 0));
    vec3 mn = min(c, min(min(n, s), min(e, w)));
    vec3 mx = max(c, max(max(n, s), max(e, w)));
    vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
    vec3 wgt = amp * (-0.2 * clamp(u_sharp, 0.0, 1.0));
    vec3 r = clamp((c + (n + s + e + w) * wgt) / (1.0 + 4.0 * wgt), 0.0, 1.0);
    float l = luma(r);
    float lb = luma(texture(u_blur, v_uv).rgb);
    float mid = 1.0 - abs(2.0 * l - 1.0);
    r = clamp(r + (l - lb) * u_clarity * mid, 0.0, 1.0);
    // Tone: the luma curve moves all three channels by the same amount, so hues do not shift and colours do
    // not get more saturated as contrast rises (a per-channel curve would push dark reds and neons to clip).
    l = luma(r);
    float lt = scurve(l, u_pivot > 0.0 ? u_pivot : 0.5, u_contrast);
    r = clamp(r + (lt - l), 0.0, 1.0);
    // Split toning: tints that fade out towards mid-grey, weighted so pure black and white stay put.
    l = luma(r);
    float sh = clamp(1.0 - 2.0 * l, 0.0, 1.0) * 4.0 * l;       // peaks at l = 0.25, 0 at black
    float hi = clamp(2.0 * l - 1.0, 0.0, 1.0) * 4.0 * (1.0 - l); // peaks at l = 0.75, 0 at white
    r = clamp(r + u_shadows * sh + u_highlights * hi, 0.0, 1.0);
    // Colour: plain saturation, then vibrance (more for muted colours, none for colours already saturated).
    l = luma(r);
    float chroma = max(r.r, max(r.g, r.b)) - min(r.r, min(r.g, r.b));
    r = clamp(mix(vec3(l), r, 1.0 + u_sat + u_vibrance * (1.0 - chroma)), 0.0, 1.0);
    o = vec4(mix(c, r, m), 1.0);
}
