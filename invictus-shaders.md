# What the Invictus shaders say the material model is

Cross Racing Championship ships its shader source: `Complex.fx`, `Chassis.fx`,
`IntoDepthShadowTexture.fx` and 208 compiled-permutation `.psh`/`.vsh` files.
It is the vendor's own documentation of the material model — with Hungarian
comments — and it settles several things that were being inferred from data.

**This is CRC's shader set, and CRC is a later engine revision than SLRR.**
CRC's 8,503 v4 materials use eight flag bits plus a `0xFFFFFA` sentinel,
overlap the two reflection bits on 3,586 materials, and carry 399 bump maps to
SLRR's one. So the *concepts* transfer; the *bit assignments* do not, and the
one time that was assumed it was wrong.

## The permutation names are the material model

Every shader is named from what the material asks for:

```
Col                 the material's own diffuse colour, no texture
Tex                 one texture, Sampler0 (layer 1)
ColTex              material colour as layer 1, texture on Sampler1 (layer 2)
Tex2 / ColTex2      two textures / colour plus two
Tex3                three
Layered             the generic layered path
Masked...Reflection reflection masked, as opposed to plain Reflection
Specular, ParaReflection (dual-paraboloid), Bump
_Normal _Lightmapped _Hemi _Slot _PalSkinned     lighting variants
```

`ColTex` is the one that matters for reading SLRR's files: it samples
**Sampler1**, the second layer, and blends it against `diffuse_color`. That is
exactly the 1,124 SLRR materials that name the second texture slot and no
first one — the material colour *is* layer 1 for them, which is why reading
only slot 0 left the city's shopfronts blank.

## Eight layer modes, an enum and not a bitfield

```
1 MULTIPLY     l1 * l2
2 MULTIPLY2X   2 * (l1 * l2)
3 ADD          l1 + layer_const.b * l2
4 SCREEN       l1 + l2 - l1*l2
5 BLENDTA      lerp(l1, l2, l2.a)                     <- layer 2's own alpha
6 BLENDVAT     lerp(l1, l2, saturate((vA - lerp(l1.a, 1-l2.a, k))*4 + 0.5))
7 BLENDC       lerp(l1, l2, layer_const.b)            <- a constant
8 BLENDVA      lerp(l1, l2, vertexAlpha)              <- the vertex colour
```

The host's `kByLayer2Alpha` is **BLENDTA** and `kByVertexColour` is
**BLENDVA** — both real. `kByLayer1Alpha` is **not** one of the modes: layer
1's alpha appears only inside BLENDVAT, mixed with the vertex alpha and a
constant. So the third candidate the car-body work was testing never existed,
which agrees with the render comparison that picked layer 2's alpha.

## The reflection mask is a weighted sum of alphas

```hlsl
mask_values = (layer1.a, layer2.a, layer3.a, vertexColour.a)

vColorOut.rgb = layer_color.rgb * diffuse.rgb +
    (dot(mask_values, specrefmask_weights) + specrefmask_const.b) *
        (specular * texCUBE(Sampler6, iSpecularCube) +
         specular.a * (fresnel.r + fresnel.g*angle*angle) * refl);
```

So "masked" versus "plain" is a shader permutation, and the *direction* is
just the sign of a weight: weights `(0,-1,0,0)` with a constant of 1 give
`1 - layer2.a`, the "complement of the secondary alpha" openslrr describes.
The host's `reflectMaskedByAlpha` is that special case. Note also that the
same mask scales **specular and reflection together** — they are one term.

Two more things the constants name outright:

```hlsl
float4 MaterialSpecular : register(c16);    // .a = reflection intensity
float4 Tex1Transform, Tex2Transform, Tex3Transform;   // layer 1, 2, 3
sampler Sampler0..8  // layer1 layer2 layer3 bump lightmap hemi2 speccube refl1 refl2
```

`MaterialSpecular.a` confirms `reflectIntensity`. `Chassis.fx` adds a
`Tex4Transform`, so the car shader has a fourth layer the world shader does
not.

## Two SLRR v4 material members are still unread

Walking every v4 material block and logging the keys the host skips leaves
exactly two:

```
0x06000005   597 materials
0x05000000    10 materials
```

`0x06000005` is a sixth texture slot and it lives **only in `objects/`** — 597
of 597. 577 of them carry flags `0x3` (the ColTex family), its channel is 0 on
595 and 1 on 2, and it never appears beside an emissive map. Against the
sampler table above, the lightmap is the obvious candidate: baked lighting is
exactly what a placed map object has and a car does not. It is now parsed into
`ScxMaterial::slot5` so it can be measured rather than skipped, and nothing
reads it yet.

That also puts a caveat on the key→meaning map beyond 0 and 1. The host reads
`0x06000002` as bump, `0x06000003` as reflection and `0x06000004` as emissive;
the sampler order would make 2 the third layer and 3 the bump. Only one SLRR
material carries key 2, so both readings survive it — but key 3 is on 1,406
materials, and 1,406 bump maps contradicts the map-side count of zero, while
"a reflection marker whose index resolves to nothing" is what the car data
actually shows. The current reading stands on that, not on the shader order.
