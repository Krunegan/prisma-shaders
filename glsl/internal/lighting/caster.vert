// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

in vec3 inPosition;
in vec2 inTexCoord;
uniform mat4 uMVP;
out vec2 vTexCoord;
#ifdef LAMP
out float vDistance;
#endif
#ifdef ARRAY
in uint inLayer;
flat out uint vLayer;
#endif
#ifdef SKINNED
in vec4 inWeights;
in uvec4 inJointIDs;
layout(std140) uniform JointMatrices {
	mat4 joints[1024];
};
#endif
void main()
{
	vTexCoord = inTexCoord;
#ifdef ARRAY
	vLayer = inLayer;
#endif
	vec4 pos = vec4(inPosition, 1.0);
#ifdef SKINNED
	// Same as Luanti's object_shader
	if (inWeights != vec4(0.0)) {
		mat4 skin = inWeights.x * joints[inJointIDs.x] + inWeights.y * joints[inJointIDs.y] +
			inWeights.z * joints[inJointIDs.z] + inWeights.w * joints[inJointIDs.w];
		pos = vec4((skin * pos).xyz, 1.0);
	}
#endif
	gl_Position = uMVP * pos;
#ifdef LAMP
	vDistance = gl_Position.w;
#endif
}
