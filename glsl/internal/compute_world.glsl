// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

// ---- Compute pass ----
// The buffer of #prisma target, one texel for each node, read (imageLoad) and
// written (imageStore) in place. Its sampler has the same texture: texelFetch
// of the texels this pass doesn't write is safe.
layout(binding = 0, @IMAGE_FORMAT@) uniform restrict image3D prismaImage;
// The texel this invocation works on (worldCellOf() gives its node)
#define prismaVoxel ivec3(gl_GlobalInvocationID)
