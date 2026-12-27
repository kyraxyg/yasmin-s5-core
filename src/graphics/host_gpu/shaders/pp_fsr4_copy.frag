#version 450

// Copies the finished 1920x1080 picture of FSR 4 (temporalUpscaler.h) into the game's two upscaling
// targets, with a Catmull-Rom filter where their size differs.

layout(set = 0, binding = 1) uniform sampler2D Picture; // linear, clamped
layout(push_constant) uniform Params {
	vec2 renderSize;
	vec2 outputSize;
} params;

layout(location = 0) out vec4 Frame;
layout(location = 1) out vec4 History;

void main() {
	vec2 size   = vec2(textureSize(Picture, 0));
	vec2 uv     = gl_FragCoord.xy / params.outputSize;
	vec2 pos    = uv * size;
	vec2 center = floor(pos - 0.5) + 0.5;
	vec2 f      = pos - center;
	vec2 w0     = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1     = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2     = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3     = f * f * (-0.5 + 0.5 * f);
	vec2 w12    = w1 + w2;
	vec2 p0     = (center - 1.0) / size;
	vec2 p12    = (center + w2 / w12) / size;
	vec2 p3     = (center + 2.0) / size;
	// The four corner taps weigh almost nothing.
	vec3  sum = textureLod(Picture, p12, 0.0).rgb * (w12.x * w12.y);
	float weight = w12.x * w12.y;
	sum += textureLod(Picture, vec2(p12.x, p0.y), 0.0).rgb * (w12.x * w0.y);
	sum += textureLod(Picture, vec2(p12.x, p3.y), 0.0).rgb * (w12.x * w3.y);
	sum += textureLod(Picture, vec2(p0.x, p12.y), 0.0).rgb * (w0.x * w12.y);
	sum += textureLod(Picture, vec2(p3.x, p12.y), 0.0).rgb * (w3.x * w12.y);
	weight += w12.x * (w0.y + w3.y) + w12.y * (w0.x + w3.x);
	vec4 result = vec4(max(sum / weight, vec3(0.0)), 1.0);
	Frame   = result;
	History = result;
}
