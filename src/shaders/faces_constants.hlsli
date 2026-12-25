// What faces.cpp tells the shaders, the same layout as Faces::Constants. Places in the picture go from 0 to 1.
cbuffer FaceConstants : register(b1)
{
	float4 region;         // left, top, right, bottom: where there is anything about faces now
	float4 regionBefore;   // and in the last picture
	float4 boxes[8];       // the square each job was cut from: left, top, 1 / width, 1 / height
	uint4 jobs[2];         // the job in each place, 0 = none
	uint4 fresh[2];        // jobs that start with this picture
	uint4 ages[2];         // how many pictures ago they started
	float4 strengths[2];   // how much the picture gets of an answer
	float4 eyeStrengths[2];
	uint4 whose[2];        // which of the nearest faces each job is for
	float2 placeSize;      // of the texture that says where everything was
	float2 findScale;      // of the whole picture per pixel of the small one
	uint findRows;         // of the small picture that are used; the rest is black
	float part;            // of the movement since the last picture: 1, or a half in the picture between the two
	uint2 unused;
	float4 sharpStrengths[2]; // sharper faces, 0 = that job has none
};
static const uint kSize = 160;                           // of the square around the face, as in shared.h
// What the card finds out itself, at the last moment, in a small buffer: for each place the job whose answer is in
// the texture, the answer's share of what the picture gets now, and if it has just come. Then what faces.cpp reads: how many answers
// there have been, the sum of their ages and the last one's age. Last the eyes of each place's face: in the job's picture,
// and how sure they are, 32 bytes for each.
static const uint kHave = 0, kShare = 32, kNew = 64, kCounts = 96, kEyes = 128;
