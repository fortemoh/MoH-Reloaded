// tr_mtl_final.metal -- the last pass of every frame: copies the offscreen scene target into the drawable,
// applies the gamma ramp (GL1 loads the same 256-entry table into the display's hardware gamma), then the
// picture's grade, r_contrast and r_vibrance (vulkan-reloaded's output.frag).

#include <metal_stdlib>
using namespace metal;

struct MbFinalVertexOut
{
	float4 position [[position]];
};

// What the pass reads (tr_mtl.m's mbFinal_t, the same layout): CPU-baked FP32 LUT per channel
// (gamma + contrast, and pow(2.2) linear light when hasVibrance != 0). Stored as three float[256]
// arrays (3,088 bytes total, well inside Metal's 4 KB inline constant buffer limit) in full FP32
// to avoid FP16 subnormal banding near black.
struct MbFinal
{
	float	lutR[256];
	float	lutG[256];
	float	lutB[256];
	float	vibrance;		// r_vibrance
	uint	hasVibrance;	// 1 when vibrance != 1.0 (LUT holds linear light)
	float	pad0;
	float	pad1;
};

// One triangle covering the whole target: (-1,-1), (3,-1), (-1,3).
vertex MbFinalVertexOut mb_final_vs( uint vid [[vertex_id]] )
{
	float2 uv = float2( ( vid << 1 ) & 2, vid & 2 );
	MbFinalVertexOut out;
	out.position = float4( uv * 2.0f - 1.0f, 0.0f, 1.0f );
	return out;
}

// The scene target and the drawable have the same size, so the copy is a plain texel read.
fragment half4 mb_final_fs( MbFinalVertexOut in [[stage_in]],
	texture2d<half, access::read> scene [[texture(0)]],
	constant MbFinal &fin [[buffer(0)]] )
{
	half3 s = scene.read( uint2( in.position.xy ) ).rgb;
	uint3 i = min( uint3( saturate( s ) * 255.0h + 0.5h ), 255u );
	float3 c = float3( fin.lutR[i.r], fin.lutG[i.g], fin.lutB[i.b] );

	// r_vibrance: the colour saturation, away from or toward the gray of the same BT.709 luma in linear light
	if ( fin.hasVibrance ) {
		float3 l = max( mix( float3( dot( c, float3( 0.2126f, 0.7152f, 0.0722f ) ) ), c, fin.vibrance ), float3( 0.0f ) );

		c = pow( l, float3( 1.0f / 2.2f ) );
	}
	return half4( half3( clamp( c, 0.0f, 1.0f ) ), 1.0h );
}

// The last picture as the first draw of the next scene (tr_mtl.m's MB_Underlay): read only where nothing opaque covers it.
fragment half4 mb_underlay_fs( MbFinalVertexOut in [[stage_in]],
	texture2d<half, access::read> last [[texture(0)]] )
{
	return half4( last.read( uint2( in.position.xy ) ).rgb, 1.0h );
}
