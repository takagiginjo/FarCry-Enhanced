// Engine-independent SDR display-linear grading. G: preset mix, saturation factor,
// signed contrast, signed temperature. Zero preset / 1 sat / 0 contrast / 0 temp is identity.
float3 GughechGrade(float3 rgb,float4 G){
    [branch] if(G.x==0 && G.y==1 && G.z==0 && G.w==0) return rgb;
    const float3 Y=float3(.2126,.7152,.0722);
    float preset=saturate(G.x);
    float3 c=max(rgb,0);
    float l=dot(c,Y);
    // Multiplicative white balance: black stays black, no blue additive veil.
    float t=clamp(G.w-.22*preset,-1,1);
    float3 gain=float3(1+.12*t,1-.012*t,1-.12*t);
    float3 balanced=c*gain;
    c=balanced*(l/max(dot(balanced,Y),1e-6));
    // Preserve luminance during saturation; cooler preset remains restrained.
    c=lerp(l.xxx,c,G.y*(1-.18*preset));
    // Contrast about the luminance, not three independent channel curves.
    float k=clamp(G.z+.22*preset,-1,1);
    float q=saturate(l);
    float target=lerp(q,q*q*(3-2*q),max(k,0));
    // Negative contrast compresses highlights and lifts midtones gently, anchored at black/white.
    if(k<0) target=lerp(q,q+(0.5-q)*4*q*(1-q)*.55,-k);
    c*=l>1e-6?target/l:1;
    // Preserve channel ratios for out-of-gamut highlights; no per-channel hard clipping.
    return max(c,0)/max(1,max(c.r,max(c.g,c.b)));
}
