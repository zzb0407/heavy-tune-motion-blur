// motion-blur.shader — for obs-shaderfilter (no compile needed)
// Drop this file into obs-shaderfilter, or load it as a Shader filter.
// Based on exeldro/obs-shaderfilter data/examples/motion_blur.shader
// previous_output feedback pattern.
//
// Uniforms provided by obs-shaderfilter:
//   image           - current frame
//   previous_output - previous frame output (feedback)

uniform float blur_amount = 0.55; // 0.0 - 1.0
uniform float motion_threshold = 0.02;

float4 mainImage(VertData v_in) : TARGET
{
	float4 cur = image.Sample(textureSampler, v_in.uv);
	float4 prev = previous_output.Sample(textureSampler, v_in.uv);

	float diff = length(cur.rgb - prev.rgb);
	float weight = (diff < motion_threshold) ? 0.0 : blur_amount;
	return lerp(cur, prev, weight);
}
