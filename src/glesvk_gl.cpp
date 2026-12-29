// The GL ES 3.0 entry points, on Vulkan.
// Conventions (see docs/design.md): images keep GL's row order (row 0 is the bottom), so nothing is flipped until the present;
// GL's counter-clockwise front face is Vulkan's clockwise; depth is remapped in the vertex shader.
#define GL_GLEXT_PROTOTYPES 1
#include "glesvk_impl.h"
extern "C" double glesvk_WaitMs[3];
#include "glesvk_xlate.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <chrono>
#include <atomic>
#include <thread>
#include <mutex>

#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

using namespace glesvk;

#define GLF(Ret) extern "C" GL_APICALL Ret GL_APIENTRY

namespace
{

// ---- object tables ---------------------------------------------------------------------------------------

template<class T> struct Table
{
	std::vector<std::unique_ptr<T>> V;
	std::vector<GLuint> Free;
	Table() { V.emplace_back(nullptr); }
	GLuint Gen()
	{
		GLuint Id;
		if( !Free.empty() ) { Id = Free.back(); Free.pop_back(); V[Id].reset(new T()); }
		else { Id = (GLuint)V.size(); V.emplace_back(new T()); }
		return Id;
	}
	T* Get(GLuint Id) { return Id < V.size() ? V[Id].get() : nullptr; }
	void Del(GLuint Id) { if( Id && Id < V.size() && V[Id] ) { V[Id].reset(); Free.push_back(Id); } }
};

struct Buffer
{
	Alloc		A;
	VkDeviceSize Size = 0;
	uint64_t	LastUse = 0;
};

struct SamplerParams
{
	GLenum	MinF = GL_NEAREST_MIPMAP_LINEAR, MagF = GL_LINEAR, WrapS = GL_REPEAT, WrapT = GL_REPEAT, WrapR = GL_REPEAT;
	float	Aniso = 1.f;
	float	MaxLevel = 1000.f;	// highest level uploaded through glTexImage2D
};

struct Texture
{
	GLenum			Target = 0, IFormat = 0;
	Image			Img;
	bool			Has = false;
	SamplerParams	P;
};

struct Renderbuffer
{
	Image	Img;
	bool	Has = false;
};

struct SamplerObj { SamplerParams P; };

struct Attachment { int Kind = 0; GLuint Id = 0; int Layer = 0; };	// 1 texture, 2 renderbuffer

struct Framebuffer
{
	Attachment	Color[4], Depth;
	GLenum		DrawBuf[4] = {GL_COLOR_ATTACHMENT0, GL_NONE, GL_NONE, GL_NONE};
	GLenum		ReadBuf = GL_COLOR_ATTACHMENT0;
};

struct VAttrib
{
	bool		Enabled = false;
	GLuint		Buf = 0;
	GLint		Size = 4;
	GLenum		Type = GL_FLOAT;
	bool		Norm = false, Integer = false;
	GLsizei		Stride = 0;
	uintptr_t	Offset = 0;
	GLuint		Divisor = 0;
};

struct VertexArray
{
	VAttrib	A[16];
	GLuint	Elem = 0;
};

struct ShaderObj
{
	GLenum		Type = 0;
	std::string	Source;
};

struct ProgramObj
{
	GLuint		VS = 0, FS = 0;
	std::map<std::string, int> Attribs;
	bool		Linked = false;
	std::string	Log;
	Translation	T;
	VkShaderModule VSM = VK_NULL_HANDLE, FSM = VK_NULL_HANDLE;
	VkDescriptorSetLayout DSL = VK_NULL_HANDLE;
	VkPipelineLayout PL = VK_NULL_HANDLE;
	std::vector<uint8_t> Loose;			// shadow of the loose uniform block
	std::vector<int>	Unit;			// per uniform: the texture unit of a sampler
	std::vector<int>	LocUniform;		// GL location -> uniform index
	std::vector<GLuint>	BlockPoint;		// per block: the binding point
	bool		LooseDirty = true;
	VkBuffer	LooseBuf = VK_NULL_HANDLE;	// last upload into the ring
	VkDeviceSize LooseOffset = 0;
	uint64_t	LooseSerial = 0;			// command buffer the upload belongs to
	int			Id = 0;
	~ProgramObj();
};

ProgramObj::~ProgramObj()
{
	VkShaderModule A = VSM, B = FSM;
	VkDescriptorSetLayout L = DSL;
	VkPipelineLayout P = PL;
	if( A || B || L || P )
		Retire([A, B, L, P]()
		{
			if( A ) vkDestroyShaderModule(D.Dev, A, nullptr);
			if( B ) vkDestroyShaderModule(D.Dev, B, nullptr);
			if( P ) vkDestroyPipelineLayout(D.Dev, P, nullptr);
			if( L ) vkDestroyDescriptorSetLayout(D.Dev, L, nullptr);
		});
}

struct UboBinding { GLuint Buf = 0; VkDeviceSize Offset = 0, Size = 0; };

struct GLState
{
	GLuint		ArrayBuf = 0, UniformBuf = 0, Program = 0, VAO = 0, DrawFB = 0, ReadFB = 0, RB = 0;
	int			Unit = 0;
	GLuint		Tex2D[32] = {}, TexCube[32] = {}, TexArr[32] = {}, Samp[32] = {};
	GLuint		PackBuf = 0;
	GLint		PackAlign = 4, PackRowLength = 0;
	UboBinding	Ubo[16];
	bool		Blend = false, Cull = false, DepthTest = false, Scissor = false, PolyOffset = false;
	GLenum		SrcRGB = GL_ONE, DstRGB = GL_ZERO, SrcA = GL_ONE, DstA = GL_ZERO;
	GLenum		DepthFunc = GL_LESS, CullFace = GL_BACK, FrontFace = GL_CCW;
	bool		DepthMask = true;
	bool		ColorMask[4] = {true, true, true, true};
	float		DepthNear = 0.f, DepthFar = 1.f;
	GLint		Viewport[4] = {0, 0, 0, 0}, ScissorRect[4] = {0, 0, 0, 0};
	float		ClearColor[4] = {0, 0, 0, 0}, ClearDepth = 1.f;
	float		PolyFactor = 0.f, PolyUnits = 0.f;
	float		AttribConst[16][4];
	GLint		UnpackAlign = 4;
	bool		ViewportSet = false, ScissorSet = false;
};

Table<Buffer>		Buffers;
Table<Texture>		Textures;
Table<Renderbuffer>	Renderbuffers;
Table<SamplerObj>	Samplers;
Table<Framebuffer>	Framebuffers;
Table<VertexArray>	VAOs;
Table<ShaderObj>	Shaders;
Table<ProgramObj>	Programs;
GLState				S;
VertexArray			DefaultVAO;

Image				Back;				// framebuffer 0
Image				BackDepth;
int					BackW = 0, BackH = 0;
glesvk_PresentFn	PresentFn = nullptr;
glesvk_PresentImageFn	PresentImageFn = nullptr;
void*			PresentImageUser = nullptr;
void*				PresentUser = nullptr;
GLenum				LastError = GL_NO_ERROR;

Image				DummyImage2D, DummyImageCube, DummyImageArray;

// ---- passes and pipelines --------------------------------------------------------------------------------

struct Targets
{
	Image*	Color[4] = {};
	int		NumColor = 0;
	int		ColorLayer[4] = {};
	Image*	Depth = nullptr;
	int		W = 0, H = 0;
	bool	Valid = false;
};

struct PassState
{
	bool		Active = false;
	std::string	Sig;
	int			W = 0, H = 0;
	uint64_t	Raw[6] = {};
	int			NRaw = 0;
} Pass;

std::unordered_map<std::string, VkRenderPass>	RenderPasses;
struct FbEntry { VkFramebuffer FB; std::vector<VkImageView> Views; };
std::unordered_map<std::string, FbEntry>		FbCache;
std::unordered_map<std::string, VkPipeline>		Pipelines;
std::unordered_map<std::string, VkSampler>		SamplerCache;

// What the command buffer has bound, to skip repeats.
struct CbCache
{
	VkPipeline	Pipeline = VK_NULL_HANDLE;
	bool		ViewportOk = false, ScissorOk = false, BiasOk = false;
	float		Viewport[6] = {};
	int			Scissor[4] = {};
	float		Bias[2] = {};
	// Descriptor set, vertex and index bindings last made, so repeats are skipped.
	VkPipelineLayout LastPL = VK_NULL_HANDLE, PL = VK_NULL_HANDLE;
	VkDescriptorSet DS = VK_NULL_HANDLE;
	uint32_t	DynOffset = 0;
	bool		VValid[16] = {}, VConst[16] = {};
	VkBuffer	VBuf[16] = {};
	VkDeviceSize VOff[16] = {};
	float		VConstVal[16][4] = {};
	VkBuffer	IBuf = VK_NULL_HANDLE;
	VkDeviceSize IOff = 0;
	int			IType = -1;
} Cb;

// Small direct mapped cache in front of the string keyed maps: the same few keys come up on every draw.
static inline uint64_t HashBytes(const void* P, size_t N)
{
	uint64_t H = 1469598103934665603ull;
	const unsigned char* B = (const unsigned char*)P;
	for( size_t i = 0; i < N; i++ ) { H ^= B[i]; H *= 1099511628211ull; }
	return H;
}
template<class V> struct HashMemo
{
	struct E { std::string K; V Val{}; bool Used = false; };
	E Slots[256];
	bool Find(const void* P, size_t N, V& Out)
	{
		E& e = Slots[HashBytes(P, N) & 255];
		if( !e.Used || e.K.size() != N || memcmp(e.K.data(), P, N) ) return false;
		Out = e.Val; return true;
	}
	void Put(const void* P, size_t N, const V& Val)
	{
		E& e = Slots[HashBytes(P, N) & 255];
		e.K.assign((const char*)P, N); e.Val = Val; e.Used = true;
	}
	void Clear() { for( E& e : Slots ) e.Used = false; }
};
static HashMemo<VkDescriptorSet> DescMemo;

template<class T> std::string KeyOf(const T& V) { return std::string((const char*)&V, sizeof(T)); }

void EndPass()
{
	if( Pass.Active )
	{
		vkCmdEndRenderPass(D.Cb());
		Pass.Active = false;
	}
}

void Flush(bool Wait)
{
	EndPass();
	Submit(Wait);
}

static VkRenderPass GetRenderPassSlow(const Targets& T);
VkRenderPass GetRenderPass(const Targets& T)
{
	struct { VkFormat Color[4]; int N; VkFormat Depth; } K;
	memset(&K, 0, sizeof(K));
	for( int i = 0; i < T.NumColor; i++ ) K.Color[i] = T.Color[i]->Format;
	K.N = T.NumColor;
	K.Depth = T.Depth ? T.Depth->Format : VK_FORMAT_UNDEFINED;
	static HashMemo<VkRenderPass> Memo;
	VkRenderPass R;
	if( Memo.Find(&K, sizeof(K), R) ) return R;
	R = GetRenderPassSlow(T);
	Memo.Put(&K, sizeof(K), R);
	return R;
}
static VkRenderPass GetRenderPassSlow(const Targets& T)
{
	struct { VkFormat Color[4]; int N; VkFormat Depth; } K;
	memset(&K, 0, sizeof(K));
	for( int i = 0; i < T.NumColor; i++ ) K.Color[i] = T.Color[i]->Format;
	K.N = T.NumColor;
	K.Depth = T.Depth ? T.Depth->Format : VK_FORMAT_UNDEFINED;
	std::string Key = KeyOf(K);
	auto It = RenderPasses.find(Key);
	if( It != RenderPasses.end() ) return It->second;
	VkAttachmentDescription A[5] = {};
	VkAttachmentReference CR[4] = {}, DR{};
	int N = 0;
	for( int i = 0; i < T.NumColor; i++, N++ )
	{
		A[N].format = T.Color[i]->Format;
		A[N].samples = VK_SAMPLE_COUNT_1_BIT;
		A[N].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		A[N].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		A[N].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; A[N].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		A[N].initialLayout = A[N].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		CR[i] = {(uint32_t)N, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	}
	if( T.Depth )
	{
		A[N].format = T.Depth->Format;
		A[N].samples = VK_SAMPLE_COUNT_1_BIT;
		A[N].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		A[N].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		A[N].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; A[N].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		A[N].initialLayout = A[N].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		DR = {(uint32_t)N, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
		N++;
	}
	VkSubpassDescription SP{};
	SP.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	SP.colorAttachmentCount = T.NumColor;
	SP.pColorAttachments = CR;
	SP.pDepthStencilAttachment = T.Depth ? &DR : nullptr;
	VkSubpassDependency Dep[2] = {};
	Dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; Dep[0].dstSubpass = 0;
	Dep[0].srcStageMask = Dep[0].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	Dep[0].srcAccessMask = Dep[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	Dep[1] = Dep[0];
	Dep[1].srcSubpass = 0; Dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	VkRenderPassCreateInfo CI{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	CI.attachmentCount = N; CI.pAttachments = A; CI.subpassCount = 1; CI.pSubpasses = &SP;
	CI.dependencyCount = 2; CI.pDependencies = Dep;
	VkRenderPass RP;
	VKC(vkCreateRenderPass(D.Dev, &CI, nullptr, &RP));
	RenderPasses[Key] = RP;
	return RP;
}

Image* ImageOfAttachment(const Attachment& A)
{
	if( A.Kind == 1 ) { Texture* T = Textures.Get(A.Id); return T && T->Has ? &T->Img : nullptr; }
	if( A.Kind == 2 ) { Renderbuffer* R = Renderbuffers.Get(A.Id); return R && R->Has ? &R->Img : nullptr; }
	return nullptr;
}

Targets CurrentTargets(GLuint FbId)
{
	Targets T;
	if( FbId == 0 )
	{
		if( !Back.Img ) return T;
		T.Color[0] = &Back; T.NumColor = 1; T.Depth = BackDepth.Img ? &BackDepth : nullptr; T.W = Back.Width; T.H = Back.Height; T.Valid = true;
		return T;
	}
	Framebuffer* F = Framebuffers.Get(FbId);
	if( !F ) return T;
	for( int i = 0; i < 4; i++ )
	{
		Image* I = ImageOfAttachment(F->Color[i]);
		if( !I ) break;
		T.ColorLayer[T.NumColor] = F->Color[i].Layer;
		T.Color[T.NumColor++] = I;
	}
	T.Depth = ImageOfAttachment(F->Depth);
	if( !T.NumColor && !T.Depth ) return T;
	Image* First = T.NumColor ? T.Color[0] : T.Depth;
	T.W = First->Width; T.H = First->Height; T.Valid = true;
	return T;
}

// Begins the render pass of the targets, ending another one if it is open.
void EnsurePass(const Targets& T)
{
	{
		// Same attachments as the open pass: nothing to do, without building any keys.
		uint64_t Raw[6]; int N = 0;
		for( int i = 0; i < T.NumColor; i++ ) Raw[N++] = (uint64_t)T.Color[i]->Attach;
		Raw[N++] = T.Depth ? (uint64_t)T.Depth->Attach : 0;
		if( Pass.Active && Pass.NRaw == N && !memcmp(Pass.Raw, Raw, N * 8) && Pass.W == T.W && Pass.H == T.H )
			return;
	}
	std::vector<VkImageView> Views;
	for( int i = 0; i < T.NumColor; i++ ) Views.push_back(T.Color[i]->Attach);
	if( T.Depth ) Views.push_back(T.Depth->Attach);
	VkRenderPass RP = GetRenderPass(T);
	std::string Sig = KeyOf(RP) + std::string((const char*)Views.data(), Views.size() * sizeof(VkImageView));
	if( Pass.Active && Pass.Sig == Sig )
		return;
	EndPass();
	for( int i = 0; i < T.NumColor; i++ ) Transition(*T.Color[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	if( T.Depth ) Transition(*T.Depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
	std::string FbKey = Sig + KeyOf(T.W) + KeyOf(T.H);
	auto It = FbCache.find(FbKey);
	if( It == FbCache.end() )
	{
		VkFramebufferCreateInfo FI{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		FI.renderPass = RP; FI.attachmentCount = (uint32_t)Views.size(); FI.pAttachments = Views.data();
		FI.width = T.W; FI.height = T.H; FI.layers = 1;
		VkFramebuffer FB;
		VKC(vkCreateFramebuffer(D.Dev, &FI, nullptr, &FB));
		It = FbCache.emplace(FbKey, FbEntry{FB, Views}).first;
	}
	VkRenderPassBeginInfo BI{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	BI.renderPass = RP; BI.framebuffer = It->second.FB;
	BI.renderArea = {{0, 0}, {(uint32_t)T.W, (uint32_t)T.H}};
	vkCmdBeginRenderPass(D.Cb(), &BI, VK_SUBPASS_CONTENTS_INLINE);
	Pass.Active = true; Pass.Sig = Sig; Pass.W = T.W; Pass.H = T.H;
	{
		int N = 0;
		for( int i = 0; i < T.NumColor; i++ ) Pass.Raw[N++] = (uint64_t)T.Color[i]->Attach;
		Pass.Raw[N++] = T.Depth ? (uint64_t)T.Depth->Attach : 0;
		Pass.NRaw = N;
	}
	Cb.ViewportOk = Cb.ScissorOk = Cb.BiasOk = false;
	for( int i = 0; i < T.NumColor; i++ ) T.Color[i]->LastUse = D.CurSerial;
	if( T.Depth ) T.Depth->LastUse = D.CurSerial;
}

void DropFramebuffersUsing(Image& I)
{
	for( auto It = FbCache.begin(); It != FbCache.end(); )
	{
		bool Uses = false;
		for( VkImageView V : It->second.Views ) if( V == I.Attach || V == I.Sampled ) Uses = true;
		if( Uses )
		{
			EndPass();
			VkFramebuffer FB = It->second.FB;
			Retire([FB]() { vkDestroyFramebuffer(D.Dev, FB, nullptr); });
			It = FbCache.erase(It);
		}
		else ++It;
	}
}

// ---- conversions -----------------------------------------------------------------------------------------

VkFormat FormatOf(GLenum F)
{
	switch( F )
	{
	case GL_RGBA8: case GL_RGB8: case GL_RGB565: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA: case GL_RGB: return VK_FORMAT_R8G8B8A8_UNORM;
	case GL_RG8:		return VK_FORMAT_R8G8_UNORM;
	case GL_R8:			return VK_FORMAT_R8_UNORM;
	case GL_R16F:		return VK_FORMAT_R16_SFLOAT;
	case GL_R32F:		return VK_FORMAT_R32_SFLOAT;
	case GL_RGBA16F:	return VK_FORMAT_R16G16B16A16_SFLOAT;
	case GL_RGBA32F:	return VK_FORMAT_R32G32B32A32_SFLOAT;
	case GL_R11F_G11F_B10F:	return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
	case GL_RGB10_A2:	return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
	case GL_DEPTH32F_STENCIL8: case GL_DEPTH24_STENCIL8: case GL_DEPTH_COMPONENT16: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32F: return VK_FORMAT_D32_SFLOAT;
	case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return VK_FORMAT_BC2_UNORM_BLOCK;
	case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return VK_FORMAT_BC3_UNORM_BLOCK;
	}
	return VK_FORMAT_UNDEFINED;
}

bool IsCompressed(VkFormat F) { return F == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || F == VK_FORMAT_BC2_UNORM_BLOCK || F == VK_FORMAT_BC3_UNORM_BLOCK; }
uint32_t BlockBytes(VkFormat F) { return F == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ? 8 : 16; }

uint16_t FloatToHalf(float F)
{
	uint32_t X; memcpy(&X, &F, 4);
	uint32_t Sign = (X >> 16) & 0x8000, Exp = (X >> 23) & 0xff, Man = X & 0x7fffff;
	if( Exp == 0xff ) return (uint16_t)(Sign | 0x7c00 | (Man ? 0x200 : 0));
	int E = (int)Exp - 127 + 15;
	if( E >= 31 ) return (uint16_t)(Sign | 0x7c00);
	if( E <= 0 )
	{
		if( E < -10 ) return (uint16_t)Sign;
		Man |= 0x800000;
		uint32_t Shift = 14 - E;
		return (uint16_t)(Sign | ((Man + (1u << (Shift - 1))) >> Shift));
	}
	return (uint16_t)(Sign | (E << 10) | ((Man + 0x1000) >> 13));
}

size_t TexelBytes(GLenum Format, GLenum Type)
{
	size_t C = Format == GL_RGBA ? 4 : Format == GL_RGB ? 3 : Format == GL_RG ? 2 : 1;
	size_t B = Type == GL_FLOAT ? 4 : Type == GL_HALF_FLOAT ? 2 : 1;
	return C * B;
}

VkSamplerAddressMode Wrap(GLenum W)
{
	return W == GL_CLAMP_TO_EDGE ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : W == GL_MIRRORED_REPEAT ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

VkSampler GetSampler(const SamplerParams& P)
{
	std::string Key = KeyOf(P);
	auto It = SamplerCache.find(Key);
	if( It != SamplerCache.end() ) return It->second;
	VkSamplerCreateInfo CI{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	CI.magFilter = P.MagF == GL_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	bool MinNearest = P.MinF == GL_NEAREST || P.MinF == GL_NEAREST_MIPMAP_NEAREST || P.MinF == GL_NEAREST_MIPMAP_LINEAR;
	CI.minFilter = MinNearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	bool Mips = P.MinF != GL_NEAREST && P.MinF != GL_LINEAR;
	CI.mipmapMode = (P.MinF == GL_NEAREST_MIPMAP_NEAREST || P.MinF == GL_LINEAR_MIPMAP_NEAREST) ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
	CI.addressModeU = Wrap(P.WrapS); CI.addressModeV = Wrap(P.WrapT); CI.addressModeW = Wrap(P.WrapR);
	CI.anisotropyEnable = D.SupportsAniso && P.Aniso > 1.f;
	CI.maxAnisotropy = std::min(P.Aniso, D.Props.limits.maxSamplerAnisotropy);
	CI.minLod = 0.f;
	CI.maxLod = Mips ? (P.MaxLevel < 1000.f ? P.MaxLevel : VK_LOD_CLAMP_NONE) : 0.25f;
	CI.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
	VkSampler Sm;
	VKC(vkCreateSampler(D.Dev, &CI, nullptr, &Sm));
	SamplerCache[Key] = Sm;
	return Sm;
}

VkBlendFactor BlendFactor(GLenum F)
{
	switch( F )
	{
	case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
	case GL_ONE: return VK_BLEND_FACTOR_ONE;
	case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
	case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
	}
	return VK_BLEND_FACTOR_ONE;
}

bool TopologyOf(GLenum Mode, VkPrimitiveTopology& T)
{
	switch( Mode )
	{
	case GL_POINTS: T = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; return true;
	case GL_LINES: T = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; return true;
	case GL_LINE_STRIP: T = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; return true;
	case GL_TRIANGLES: T = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; return true;
	case GL_TRIANGLE_STRIP: T = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; return true;
	case GL_TRIANGLE_FAN: T = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; return true;
	}
	return false;
}

bool AttribFormat(const VAttrib& A, VkFormat& F)
{
	if( A.Integer && (A.Type == GL_UNSIGNED_INT || A.Type == GL_INT) )
	{
		static const VkFormat U[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT};
		static const VkFormat I[4] = {VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT};
		F = (A.Type == GL_INT ? I : U)[A.Size - 1];
		return true;
	}
	if( A.Type == GL_FLOAT )
	{
		static const VkFormat Fl[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
		F = Fl[A.Size]; return true;
	}
	if( A.Type == GL_UNSIGNED_BYTE )
	{
		static const VkFormat N[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
		static const VkFormat U[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT};
		F = A.Norm ? N[A.Size] : U[A.Size]; return true;
	}
	if( A.Type == GL_SHORT || A.Type == GL_UNSIGNED_SHORT )
	{
		static const VkFormat S[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT};
		F = S[A.Size]; return true;
	}
	return false;
}

uint32_t AttribBytes(const VAttrib& A)
{
	if( A.Integer ) return 4 * A.Size;
	return A.Size * (A.Type == GL_FLOAT ? 4 : (A.Type == GL_SHORT || A.Type == GL_UNSIGNED_SHORT) ? 2 : 1);
}

// ---- drawing ---------------------------------------------------------------------------------------------

struct PipelineKey
{
	uint64_t	Program, RenderPass;
	uint32_t	NumColor, Topology;
	uint32_t	BlendEnable, Src[2], Dst[2];
	uint32_t	ColorMask[4];
	uint32_t	DepthTest, DepthWrite, DepthFunc, HasDepth;
	uint32_t	CullMode, Bias, FrontFace;
	struct { uint32_t Format, Stride, Rate; } Attr[16];
};

VkDescriptorSet GetDescriptorSet(ProgramObj& P, const std::string& Key, const std::vector<VkWriteDescriptorSet>& Writes);

void BindProgramUniforms(ProgramObj& P) { (void)P; }

GLuint ElementBuffer() { return (S.VAO ? VAOs.Get(S.VAO) : &DefaultVAO)->Elem; }
VertexArray& CurVAO() { VertexArray* V = S.VAO ? VAOs.Get(S.VAO) : &DefaultVAO; return *V; }

void MarkBuffer(Buffer* B) { if( B ) B->LastUse = D.CurSerial; }

// Layout of an image a draw samples from.
void PrepareSampled(Image* I, const Targets& T)
{
	for( int i = 0; i < T.NumColor; i++ ) if( T.Color[i] == I ) return;	// a feedback loop: left as it is
	if( T.Depth == I ) return;
	if( I->Layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL )
	{
		EndPass();
		Transition(*I, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}
	I->LastUse = D.CurSerial;
}

Image* SampledImage(const UniformInfo& U, int Unit, VkSampler& Sm)
{
	Texture* Tx = nullptr;
	GLuint Id = U.Base == BaseType::SamplerCube ? S.TexCube[Unit] : U.Base == BaseType::Sampler2DArray ? S.TexArr[Unit] : S.Tex2D[Unit];
	if( Id ) Tx = Textures.Get(Id);
	SamplerParams SP = Tx ? Tx->P : SamplerParams();
	if( S.Samp[Unit] ) { SamplerObj* O = Samplers.Get(S.Samp[Unit]); if( O ) { float M = SP.MaxLevel; SP = O->P; SP.MaxLevel = M; } }
	Sm = GetSampler(SP);
	if( Tx && Tx->Has ) return &Tx->Img;
	return U.Base == BaseType::SamplerCube ? &DummyImageCube : U.Base == BaseType::Sampler2DArray ? &DummyImageArray : &DummyImage2D;
}

void UploadImageData(Image& I, int Layer, int Level, int X, int Y, int W, int H, const void* Data, size_t Bytes);

void EnsureDummyImages()
{
	if( DummyImage2D.Img ) return;
	const uint8_t White[4 * 6] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
	VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if( !CreateImage(DummyImage2D, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, false, U) ) Fatal("dummy image", 0);
	if( !CreateImage(DummyImageCube, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 6, true, U) ) Fatal("dummy cube", 0);
	DummyImageArray.Array = true;
	if( !CreateImage(DummyImageArray, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, false, U) ) Fatal("dummy array", 0);
	UploadImageData(DummyImageArray, 0, 0, 0, 0, 1, 1, White, 4);
	UploadImageData(DummyImage2D, 0, 0, 0, 0, 1, 1, White, 4);
	for( int f = 0; f < 6; f++ ) UploadImageData(DummyImageCube, f, 0, 0, 0, 1, 1, White, 4);
}

// Per frame statistics for the log: draws, and the time spent in SwapBuffers (the wait for the display and the GPU).
static uint64_t StatDraws = 0;
static int StatPipelines = 0;
static double StatPipelineMs = 0;

// Where the CPU time goes inside the shim, per 300 frames: shader translation and link, texture and buffer
// uploads, draw recording. A single call over 8 ms is logged on its own so a hitch can be pinned to a cause.
enum { ProfLink, ProfTex, ProfBuf, ProfDraw, ProfCount };
static double ProfMs[ProfCount];
static int ProfCalls[ProfCount];
static double ProfWorst[ProfCount];
struct ProfScope
{
	int Id; std::chrono::steady_clock::time_point T0;
	explicit ProfScope(int I) : Id(I), T0(std::chrono::steady_clock::now()) {}
	~ProfScope()
	{
		double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - T0).count();
		ProfMs[Id] += Ms; ProfCalls[Id]++;
		if( Ms > ProfWorst[Id] ) ProfWorst[Id] = Ms;
		if( Ms > 8.0 && Id != ProfDraw ) fprintf(stderr, "[glesvk] slow %s call: %.1f ms\n", Id == ProfLink ? "link" : Id == ProfTex ? "texture upload" : "buffer", Ms);
	}
};

// Compiled pipelines survive between runs: the cache is read from and written to GLESVK_PIPELINE_CACHE, so a state
// combination the driver compiled once costs nothing the next time the game starts.
static VkPipelineCache PipeCache = VK_NULL_HANDLE;
static int PipeUnsaved = 0;

static VkPipelineCache GetPipeCache()
{
	if( PipeCache ) return PipeCache;
	std::vector<char> Data;
	if( const char* Path = getenv("GLESVK_PIPELINE_CACHE") )
		if( FILE* F = fopen(Path, "rb") )
		{
			fseek(F, 0, SEEK_END);
			long N = ftell(F);
			fseek(F, 0, SEEK_SET);
			if( N > 0 ) { Data.resize((size_t)N); if( fread(Data.data(), 1, (size_t)N, F) != (size_t)N ) Data.clear(); }
			fclose(F);
		}
	VkPipelineCacheCreateInfo CI{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
	CI.initialDataSize = Data.size(); CI.pInitialData = Data.empty() ? nullptr : Data.data();
	if( vkCreatePipelineCache(D.Dev, &CI, nullptr, &PipeCache) != VK_SUCCESS )
	{
		CI.initialDataSize = 0; CI.pInitialData = nullptr;
		if( vkCreatePipelineCache(D.Dev, &CI, nullptr, &PipeCache) != VK_SUCCESS ) PipeCache = VK_NULL_HANDLE;
		Data.clear();
	}
	fprintf(stderr, "[glesvk] pipeline cache loaded: %zu bytes\n", Data.size());
	return PipeCache;
}

static void SavePipeCache()
{
	const char* Path = getenv("GLESVK_PIPELINE_CACHE");
	if( !Path || !PipeCache || PipeUnsaved < 8 ) return;
	size_t N = 0;
	if( vkGetPipelineCacheData(D.Dev, PipeCache, &N, nullptr) != VK_SUCCESS || !N ) return;
	std::vector<char> Data(N);
	if( vkGetPipelineCacheData(D.Dev, PipeCache, &N, Data.data()) != VK_SUCCESS ) return;
	// The disk write takes about 90 ms on the console, so it runs on its own thread (it stalled the frame every time).
	static std::atomic<bool> Writing{false};
	if( Writing.exchange(true) ) return;
	std::thread([Data = std::move(Data), N, Final = std::string(Path), New = PipeUnsaved]
	{
		std::string Tmp = Final + ".tmp";
		if( FILE* F = fopen(Tmp.c_str(), "wb") )
		{
			bool Ok = fwrite(Data.data(), 1, N, F) == N;
			Ok = (fclose(F) == 0) && Ok;
			if( Ok && rename(Tmp.c_str(), Final.c_str()) == 0 )
				fprintf(stderr, "[glesvk] pipeline cache saved: %zu bytes, %d new pipelines\n", N, New);
		}
		Writing = false;
	}).detach();
	PipeUnsaved = 0;
}

void DoDraw(GLenum Mode, GLsizei Count, bool Indexed, GLenum IndexType, uintptr_t IndexOffset, GLsizei Instances, GLint BaseVertex, GLint FirstVertex)
{
	ProfScope Prof(ProfDraw);
	ProgramObj* P = Programs.Get(S.Program);
	if( !P || !P->Linked || Count <= 0 ) return;
	VkPrimitiveTopology Topo;
	if( !TopologyOf(Mode, Topo) ) return;
	Targets T = CurrentTargets(S.DrawFB);
	if( !T.Valid ) return;
	EnsureDummyImages();
	StatDraws++;

	// Samplers first: a texture that was a render target has to change layout outside a pass.
	struct Bound { const UniformInfo* U; Image* Img; VkSampler Sm; };
	static std::vector<Bound> Samp;
	Samp.clear();
	for( size_t i = 0; i < P->T.Layout.Uniforms.size(); i++ )
	{
		const UniformInfo& U = P->T.Layout.Uniforms[i];
		if( !U.IsSampler() ) continue;
		VkSampler Sm;
		Image* I = SampledImage(U, P->Unit[i], Sm);
		Samp.push_back({&U, I, Sm});
	}
	for( Bound& B : Samp ) PrepareSampled(B.Img, T);
	EnsurePass(T);

	VertexArray& VA = CurVAO();
	Framebuffer* FB = S.DrawFB ? Framebuffers.Get(S.DrawFB) : nullptr;

	// Pipeline.
	PipelineKey K;
	memset(&K, 0, sizeof(K));
	K.Program = (uint64_t)P->Id;
	{
		VkRenderPass RP = GetRenderPass(T);
		K.RenderPass = (uint64_t)RP;
	}
	K.NumColor = T.NumColor; K.Topology = Topo;
	K.BlendEnable = S.Blend; K.Src[0] = S.SrcRGB; K.Src[1] = S.SrcA; K.Dst[0] = S.DstRGB; K.Dst[1] = S.DstA;
	for( int i = 0; i < T.NumColor; i++ )
	{
		bool On = S.DrawFB == 0 || (FB && FB->DrawBuf[i] == GL_COLOR_ATTACHMENT0 + i);
		K.ColorMask[i] = On ? (S.ColorMask[0] | S.ColorMask[1] << 1 | S.ColorMask[2] << 2 | S.ColorMask[3] << 3) : 0;
	}
	K.HasDepth = T.Depth != nullptr;
	K.DepthTest = S.DepthTest && T.Depth; K.DepthWrite = S.DepthMask && T.Depth; K.DepthFunc = S.DepthFunc;
	K.CullMode = S.Cull ? S.CullFace : 0;
	K.Bias = S.PolyOffset;
	K.FrontFace = S.FrontFace;
	static std::vector<int> Locs;
	Locs.clear();
	for( int L : P->T.AttribLocations ) if( L < 16 && std::find(Locs.begin(), Locs.end(), L) == Locs.end() ) Locs.push_back(L);
	std::sort(Locs.begin(), Locs.end());
	for( int L : Locs )
	{
		VAttrib& A = VA.A[L];
		VkFormat F = VK_FORMAT_R32G32B32A32_SFLOAT;
		uint32_t Stride = 0, Rate = 0;
		if( A.Enabled && AttribFormat(A, F) )
		{
			Stride = A.Stride ? A.Stride : AttribBytes(A);
			Rate = A.Divisor ? 1 : 0;
		}
		else
			F = VK_FORMAT_R32G32B32A32_SFLOAT;
		K.Attr[L] = {(uint32_t)F, Stride, Rate};
		if( !(A.Enabled) ) K.Attr[L].Stride = 0xffffffffu;	// marks a constant attribute
	}
	static HashMemo<VkPipeline> PipeMemo;
	VkPipeline Pipe = VK_NULL_HANDLE;
	if( !PipeMemo.Find(&K, sizeof(K), Pipe) )
	{
	std::string Key = KeyOf(K);
	auto PIt = Pipelines.find(Key);
	if( PIt != Pipelines.end() ) Pipe = PIt->second;
	else
	{
		VkPipelineShaderStageCreateInfo St[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
		St[0].stage = VK_SHADER_STAGE_VERTEX_BIT; St[0].module = P->VSM; St[0].pName = "main";
		St[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; St[1].module = P->FSM; St[1].pName = "main";
		std::vector<VkVertexInputBindingDescription> VB;
		std::vector<VkVertexInputAttributeDescription> VAD;
		for( int L : Locs )
		{
			bool Constant = K.Attr[L].Stride == 0xffffffffu;
			VB.push_back({(uint32_t)L, Constant ? 0u : K.Attr[L].Stride, K.Attr[L].Rate ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
			VAD.push_back({(uint32_t)L, (uint32_t)L, (VkFormat)K.Attr[L].Format, 0});
		}
		VkPipelineVertexInputStateCreateInfo VI{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		VI.vertexBindingDescriptionCount = (uint32_t)VB.size(); VI.pVertexBindingDescriptions = VB.data();
		VI.vertexAttributeDescriptionCount = (uint32_t)VAD.size(); VI.pVertexAttributeDescriptions = VAD.data();
		VkPipelineInputAssemblyStateCreateInfo IA{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		IA.topology = Topo;
		VkPipelineViewportStateCreateInfo VP{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		VP.viewportCount = VP.scissorCount = 1;
		VkPipelineRasterizationStateCreateInfo RS{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		RS.polygonMode = VK_POLYGON_MODE_FILL;
		RS.cullMode = !S.Cull ? VK_CULL_MODE_NONE : S.CullFace == GL_FRONT ? VK_CULL_MODE_FRONT_BIT : S.CullFace == GL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_AND_BACK;
		RS.frontFace = S.FrontFace == GL_CW ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;	// GL's counter-clockwise, seen without a y flip
		RS.depthBiasEnable = S.PolyOffset;
		RS.lineWidth = 1.f;
		VkPipelineMultisampleStateCreateInfo MS{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		MS.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
		VkPipelineDepthStencilStateCreateInfo DS{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		DS.depthTestEnable = K.DepthTest; DS.depthWriteEnable = K.DepthWrite;
		DS.depthCompareOp = (VkCompareOp)(S.DepthFunc - GL_NEVER);
		VkPipelineColorBlendAttachmentState CBA[4] = {};
		for( int i = 0; i < T.NumColor; i++ )
		{
			CBA[i].blendEnable = S.Blend;
			CBA[i].srcColorBlendFactor = BlendFactor(S.SrcRGB); CBA[i].dstColorBlendFactor = BlendFactor(S.DstRGB);
			CBA[i].srcAlphaBlendFactor = BlendFactor(S.SrcA); CBA[i].dstAlphaBlendFactor = BlendFactor(S.DstA);
			CBA[i].colorBlendOp = CBA[i].alphaBlendOp = VK_BLEND_OP_ADD;
			CBA[i].colorWriteMask = K.ColorMask[i];
		}
		VkPipelineColorBlendStateCreateInfo CB{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		CB.attachmentCount = T.NumColor; CB.pAttachments = CBA;
		VkDynamicState Dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
		VkPipelineDynamicStateCreateInfo DY{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
		DY.dynamicStateCount = 3; DY.pDynamicStates = Dyn;
		VkGraphicsPipelineCreateInfo PI{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		PI.stageCount = 2; PI.pStages = St; PI.pVertexInputState = &VI; PI.pInputAssemblyState = &IA; PI.pViewportState = &VP;
		PI.pRasterizationState = &RS; PI.pMultisampleState = &MS; PI.pDepthStencilState = T.Depth ? &DS : nullptr;
		PI.pColorBlendState = &CB; PI.pDynamicState = &DY; PI.layout = P->PL; PI.renderPass = (VkRenderPass)K.RenderPass;
		auto PT0 = std::chrono::steady_clock::now();
		VKC(vkCreateGraphicsPipelines(D.Dev, GetPipeCache(), 1, &PI, nullptr, &Pipe));
		StatPipelines++; PipeUnsaved++;
		StatPipelineMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - PT0).count();
		Pipelines[Key] = Pipe;
	}
	PipeMemo.Put(&K, sizeof(K), Pipe);
	}
	VkCommandBuffer C = D.Cb();
	if( Cb.Pipeline != Pipe )
	{
		vkCmdBindPipeline(C, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipe);
		Cb.Pipeline = Pipe;
	}

	// Dynamic state.
	{
		float Vp[6] = {(float)S.Viewport[0], (float)S.Viewport[1], (float)S.Viewport[2], (float)S.Viewport[3], S.DepthNear, S.DepthFar};
		if( !S.ViewportSet ) { Vp[0] = 0; Vp[1] = 0; Vp[2] = (float)T.W; Vp[3] = (float)T.H; }
		if( !Cb.ViewportOk || memcmp(Cb.Viewport, Vp, sizeof(Vp)) )
		{
			VkViewport V{Vp[0], Vp[1], Vp[2], Vp[3], std::min(std::max(Vp[4], 0.f), 1.f), std::min(std::max(Vp[5], 0.f), 1.f)};
			vkCmdSetViewport(C, 0, 1, &V);
			memcpy(Cb.Viewport, Vp, sizeof(Vp)); Cb.ViewportOk = true;
		}
		int Sc[4] = {0, 0, T.W, T.H};
		if( S.Scissor && S.ScissorSet ) { Sc[0] = S.ScissorRect[0]; Sc[1] = S.ScissorRect[1]; Sc[2] = S.ScissorRect[2]; Sc[3] = S.ScissorRect[3]; }
		// Vulkan wants a rectangle inside the framebuffer.
		int X0 = std::max(Sc[0], 0), Y0 = std::max(Sc[1], 0), X1 = std::min(Sc[0] + Sc[2], T.W), Y1 = std::min(Sc[1] + Sc[3], T.H);
		Sc[0] = X0; Sc[1] = Y0; Sc[2] = std::max(X1 - X0, 0); Sc[3] = std::max(Y1 - Y0, 0);
		if( !Cb.ScissorOk || memcmp(Cb.Scissor, Sc, sizeof(Sc)) )
		{
			VkRect2D R{{Sc[0], Sc[1]}, {(uint32_t)Sc[2], (uint32_t)Sc[3]}};
			vkCmdSetScissor(C, 0, 1, &R);
			memcpy(Cb.Scissor, Sc, sizeof(Sc)); Cb.ScissorOk = true;
		}
		float Bias[2] = {S.PolyUnits, S.PolyFactor};
		if( S.PolyOffset && (!Cb.BiasOk || memcmp(Cb.Bias, Bias, sizeof(Bias))) )
		{
			vkCmdSetDepthBias(C, Bias[0], 0.f, Bias[1]);
			memcpy(Cb.Bias, Bias, sizeof(Bias)); Cb.BiasOk = true;
		}
	}

	// Vertex and index buffers. Only bindings that changed are issued, neighbouring locations in one call.
	{
		VkBuffer RB[16]; VkDeviceSize RO[16];
		int RunStart = -1, RunEnd = -1;
		auto FlushRun = [&]()
		{
			if( RunStart >= 0 ) vkCmdBindVertexBuffers(C, RunStart, RunEnd - RunStart + 1, &RB[RunStart], &RO[RunStart]);
			RunStart = -1;
		};
		for( int L : Locs )
		{
			VAttrib& A = VA.A[L];
			VkBuffer Buf; VkDeviceSize Off;
			bool Const = false;
			if( A.Enabled )
			{
				Buffer* B = Buffers.Get(A.Buf);
				if( !B || !B->A.Valid() ) { Buf = D.BufHeap.Buffer(D.Slots[D.SlotIndex].Main.A); Off = D.Slots[D.SlotIndex].Main.A.Offset; }
				else { Buf = D.BufHeap.Buffer(B->A); Off = B->A.Offset + A.Offset; MarkBuffer(B); }
				if( Cb.VValid[L] && !Cb.VConst[L] && Cb.VBuf[L] == Buf && Cb.VOff[L] == Off ) continue;
			}
			else
			{
				Const = true;
				if( Cb.VValid[L] && Cb.VConst[L] && !memcmp(Cb.VConstVal[L], S.AttribConst[L], 16) ) continue;
				uint8_t* Mem = RingAlloc(16, 16, Buf, Off);
				memcpy(Mem, S.AttribConst[L], 16);
				memcpy(Cb.VConstVal[L], S.AttribConst[L], 16);
			}
			Cb.VValid[L] = true; Cb.VConst[L] = Const; Cb.VBuf[L] = Buf; Cb.VOff[L] = Off;
			RB[L] = Buf; RO[L] = Off;
			if( RunStart >= 0 && L == RunEnd + 1 ) RunEnd = L;
			else { FlushRun(); RunStart = RunEnd = L; }
		}
		FlushRun();
	}
	if( Indexed )
	{
		Buffer* B = Buffers.Get(VA.Elem);
		if( !B || !B->A.Valid() ) return;
		MarkBuffer(B);
		VkBuffer IB = D.BufHeap.Buffer(B->A); VkDeviceSize IO = B->A.Offset + IndexOffset; int IT = IndexType == GL_UNSIGNED_INT ? 1 : 0;
		if( Cb.IBuf != IB || Cb.IOff != IO || Cb.IType != IT )
		{
			vkCmdBindIndexBuffer(C, IB, IO, IT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
			Cb.IBuf = IB; Cb.IOff = IO; Cb.IType = IT;
		}
	}

	// Descriptors: the loose uniform block (dynamic offset), the blocks, the samplers.
	uint32_t DynOffset = 0;
	VkDescriptorBufferInfo BufInfos[8];
	VkDescriptorImageInfo ImgInfos[32];
	static std::vector<VkWriteDescriptorSet> W;
	W.clear();
	uint64_t DK[96]; int ND = 0;
	DK[ND++] = (uint64_t)P->Id;
	if( Cb.LastPL != P->PL ) { Cb.PL = VK_NULL_HANDLE; Cb.LastPL = P->PL; }
	if( P->T.Layout.LooseSize )
	{
		if( P->LooseDirty || P->LooseSerial != D.CurSerial )
		{
			VkBuffer B; VkDeviceSize O;
			uint8_t* Mem = RingAlloc(P->T.Layout.LooseSize, 256, B, O);
			memcpy(Mem, P->Loose.data(), P->T.Layout.LooseSize);
			P->LooseBuf = B; P->LooseOffset = O; P->LooseSerial = D.CurSerial; P->LooseDirty = false;
		}
		DynOffset = (uint32_t)P->LooseOffset;
		BufInfos[0] = {P->LooseBuf, 0, P->T.Layout.LooseSize};
		VkWriteDescriptorSet X{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		X.dstBinding = 0; X.descriptorCount = 1; X.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; X.pBufferInfo = &BufInfos[0];
		W.push_back(X);
		DK[ND++] = (uint64_t)P->LooseBuf;
	}
	for( size_t b = 0; b < P->T.Layout.Blocks.size() && b < 7; b++ )
	{
		UboBinding& U = S.Ubo[P->BlockPoint[b]];
		Buffer* B = Buffers.Get(U.Buf);
		if( !B || !B->A.Valid() ) continue;
		MarkBuffer(B);
		VkDeviceSize Range = U.Size ? U.Size : B->Size - U.Offset;
		Range = std::min<VkDeviceSize>(Range, D.Props.limits.maxUniformBufferRange);
		BufInfos[1 + b] = {D.BufHeap.Buffer(B->A), B->A.Offset + U.Offset, Range};
		VkWriteDescriptorSet X{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		X.dstBinding = P->T.Layout.Blocks[b].Binding; X.descriptorCount = 1; X.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; X.pBufferInfo = &BufInfos[1 + b];
		W.push_back(X);
		DK[ND++] = (uint64_t)BufInfos[1 + b].buffer; DK[ND++] = (uint64_t)BufInfos[1 + b].offset; DK[ND++] = (uint64_t)BufInfos[1 + b].range;
	}
	for( size_t i = 0; i < Samp.size() && i < 32; i++ )
	{
		ImgInfos[i] = {Samp[i].Sm, Samp[i].Img->Sampled, Samp[i].Img->Layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : Samp[i].Img->Layout};
		VkWriteDescriptorSet X{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		X.dstBinding = Samp[i].U->Binding; X.descriptorCount = 1; X.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; X.pImageInfo = &ImgInfos[i];
		W.push_back(X);
		DK[ND++] = (uint64_t)ImgInfos[i].sampler; DK[ND++] = (uint64_t)ImgInfos[i].imageView;
		Samp[i].Img->LastUse = D.CurSerial;
	}
	if( !W.empty() )
	{
		VkDescriptorSet DS;
		if( !DescMemo.Find(DK, ND * 8, DS) )
		{
			DS = GetDescriptorSet(*P, std::string((const char*)DK, ND * 8), W);
			DescMemo.Put(DK, ND * 8, DS);
		}
		if( Cb.PL != P->PL || Cb.DS != DS || Cb.DynOffset != DynOffset )
		{
			vkCmdBindDescriptorSets(C, VK_PIPELINE_BIND_POINT_GRAPHICS, P->PL, 0, 1, &DS, P->T.Layout.LooseSize ? 1 : 0, &DynOffset);
			Cb.PL = P->PL; Cb.DS = DS; Cb.DynOffset = DynOffset;
		}
	}

	if( Indexed )
		vkCmdDrawIndexed(C, Count, Instances, 0, BaseVertex, 0);
	else
		vkCmdDraw(C, Count, Instances, FirstVertex, 0);
}

VkDescriptorSet GetDescriptorSet(ProgramObj& P, const std::string& Key, const std::vector<VkWriteDescriptorSet>& Writes)
{
	Slot& Sl = D.Slots[D.SlotIndex];
	auto It = Sl.SetCache.find(Key);
	if( It != Sl.SetCache.end() ) return It->second;
	VkDescriptorSet Set = VK_NULL_HANDLE;
	for( int Try = 0; Try < 2 && !Set; Try++ )
	{
		if( Sl.PoolIndex < Sl.Pools.size() )
		{
			VkDescriptorSetAllocateInfo AI{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
			AI.descriptorPool = Sl.Pools[Sl.PoolIndex]; AI.descriptorSetCount = 1; AI.pSetLayouts = &P.DSL;
			if( vkAllocateDescriptorSets(D.Dev, &AI, &Set) == VK_SUCCESS ) break;
			Set = VK_NULL_HANDLE;
			Sl.PoolIndex++;
			continue;
		}
		VkDescriptorPoolSize PS[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768}};
		VkDescriptorPoolCreateInfo CI{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
		CI.maxSets = 4096; CI.poolSizeCount = 3; CI.pPoolSizes = PS;
		VkDescriptorPool Pool;
		VKC(vkCreateDescriptorPool(D.Dev, &CI, nullptr, &Pool));
		Sl.Pools.push_back(Pool);
		Sl.PoolIndex = Sl.Pools.size() - 1;
	}
	if( !Set ) Fatal("descriptor set allocation", 0);
	std::vector<VkWriteDescriptorSet> W = Writes;
	for( auto& X : W ) X.dstSet = Set;
	vkUpdateDescriptorSets(D.Dev, (uint32_t)W.size(), W.data(), 0, nullptr);
	Sl.SetCache[Key] = Set;
	return Set;
}

// ---- uploads ---------------------------------------------------------------------------------------------

// Copies texel data into an image, inline in the command stream (outside any render pass).
void UploadImageData(Image& I, int Layer, int Level, int X, int Y, int W, int H, const void* Data, size_t Bytes)
{
	EndPass();
	VkBuffer SB; VkDeviceSize SO;
	uint8_t* Mem = RingAlloc(Bytes, 16, SB, SO);
	memcpy(Mem, Data, Bytes);
	Transition(I, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	VkBufferImageCopy R{};
	R.bufferOffset = SO;
	R.imageSubresource = {I.Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)Level, (uint32_t)Layer, 1};
	R.imageOffset = {X, Y, 0};
	R.imageExtent = {(uint32_t)W, (uint32_t)H, 1};
	vkCmdCopyBufferToImage(D.Cb(), SB, I.Img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &R);
	Transition(I, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void NewBufferStore(Buffer& B, VkDeviceSize Size, bool CopyOld)
{
	Alloc Old = B.A;
	VkDeviceSize OldSize = B.Size;
	Alloc N;
	if( !D.BufHeap.Allocate(Size, 256, N) ) Fatal("buffer allocation", (int)Size);
	if( CopyOld && Old.Valid() ) memcpy(D.BufHeap.Ptr(N), D.BufHeap.Ptr(Old), std::min(OldSize, Size));
	else memset(D.BufHeap.Ptr(N), 0, std::min<VkDeviceSize>(Size, 64));
	if( Old.Valid() )
	{
		Retire([Old]() { D.BufHeap.Release(Old); });
	}
	B.A = N; B.Size = Size; B.LastUse = 0;
}

Buffer* BoundBuffer(GLenum Target)
{
	GLuint Id = Target == GL_ARRAY_BUFFER ? S.ArrayBuf : Target == GL_ELEMENT_ARRAY_BUFFER ? ElementBuffer() : Target == GL_UNIFORM_BUFFER ? S.UniformBuf : Target == GL_PIXEL_PACK_BUFFER ? S.PackBuf : 0;
	return Buffers.Get(Id);
}

bool InFlight(const Buffer& B) { return B.LastUse > D.Completed; }

}	// namespace

// =========================================================================================================
// Platform side
// =========================================================================================================

int glesvk_Init(void)
{
	if( !InitDevice() ) return 0;
	static bool Hooked = false;
	if( !Hooked )
	{
		Hooked = true;
		OnDestroyImage = [](Image& I) { DropFramebuffersUsing(I); };
		OnNewCb = []() { Cb = CbCache(); DescMemo.Clear(); };
		for( int i = 0; i < 16; i++ ) { S.AttribConst[i][0] = S.AttribConst[i][1] = S.AttribConst[i][2] = 0.f; S.AttribConst[i][3] = 1.f; }
		DefaultVAO = VertexArray();
	}
	return 1;
}

void glesvk_SetWindowSize(int Width, int Height)
{
	if( !glesvk_Init() ) return;
	if( Back.Img && BackW == Width && BackH == Height ) return;
	if( Back.Img )
	{
		EndPass();
		DestroyImage(Back);
		Back = Image();
		DestroyImage(BackDepth);
		BackDepth = Image();
	}
	BackW = Width; BackH = Height;
	if( !CreateImage(Back, VK_FORMAT_R8G8B8A8_UNORM, Width, Height, 1, 1, false,
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) )
		Fatal("default framebuffer", Width);
	if( !CreateImage(BackDepth, VK_FORMAT_D32_SFLOAT, Width, Height, 1, 1, false, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) )
		Fatal("default depth buffer", Width);
	S.ViewportSet = false;
}

void glesvk_SetPresentCallback(glesvk_PresentFn Fn, void* User) { PresentFn = Fn; PresentUser = User; }
void glesvk_SetPresentImageCallback(glesvk_PresentImageFn Fn, void* User) { PresentImageFn = Fn; PresentImageUser = User; }

static void FrameStats(double SwapMs)
{
	using Clock = std::chrono::steady_clock;
	static Clock::time_point Start = Clock::now();
	static int Frames = 0;
	static double SwapTotal = 0;
	static uint64_t DrawsBase = 0;
	Frames++;
	SwapTotal += SwapMs;
	if( Frames < 300 ) return;
	// GLESVK_STATS=1: a summary of where the time went, every 300 frames.
	static const bool Print = getenv("GLESVK_STATS") != nullptr;
	if( Print )
	{
		double Seconds = std::chrono::duration<double>(Clock::now() - Start).count();
		fprintf(stderr, "[glesvk] waits per frame: GPU behind %.1f ms, blit %.1f ms, display %.1f ms\n", glesvk_WaitMs[0] / Frames, glesvk_WaitMs[1] / Frames, glesvk_WaitMs[2] / Frames);
		glesvk_WaitMs[0] = glesvk_WaitMs[1] = glesvk_WaitMs[2] = 0;
		fprintf(stderr, "[glesvk] cpu in shim per frame: link %.1f ms (%d), textures %.1f ms (%d, worst %.1f), buffers %.1f ms (%d, worst %.1f), draws %.1f ms (worst %.2f)\n", ProfMs[ProfLink] / Frames, ProfCalls[ProfLink], ProfMs[ProfTex] / Frames, ProfCalls[ProfTex], ProfWorst[ProfTex], ProfMs[ProfBuf] / Frames, ProfCalls[ProfBuf], ProfWorst[ProfBuf], ProfMs[ProfDraw] / Frames, ProfWorst[ProfDraw]);
		memset(ProfMs, 0, sizeof(ProfMs)); memset(ProfCalls, 0, sizeof(ProfCalls)); memset(ProfWorst, 0, sizeof(ProfWorst));
		fprintf(stderr, "[glesvk] %.1f fps, %.1f ms a frame, %.0f draws a frame, %.1f ms of it in SwapBuffers, %d pipelines built in %.0f ms\n", Frames / Seconds, Seconds * 1000.0 / Frames, (double)(StatDraws - DrawsBase) / Frames, SwapTotal / Frames, StatPipelines, StatPipelineMs);
	}
	glesvk_WaitMs[0] = glesvk_WaitMs[1] = glesvk_WaitMs[2] = 0;
	memset(ProfMs, 0, sizeof(ProfMs)); memset(ProfCalls, 0, sizeof(ProfCalls)); memset(ProfWorst, 0, sizeof(ProfWorst));
	StatPipelines = 0; StatPipelineMs = 0;
	// Saved when there are new pipelines; the write happens off the frame thread.
	SavePipeCache();
	Start = Clock::now(); Frames = 0; SwapTotal = 0; DrawsBase = StatDraws;
}

void glesvk_SwapBuffers(void)
{
	if( !Back.Img ) return;
	auto T0 = std::chrono::steady_clock::now();
	struct Done { std::chrono::steady_clock::time_point T0; ~Done() { FrameStats(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - T0).count()); } } Guard{T0};
	EndPass();
	if( PresentImageFn )
	{
		// On the GPU: submit without waiting, the presenter blits the image to the display on the same queue.
		Transition(Back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		Flush(false);
		if( PresentImageFn(Back.Img, BackW, BackH, PresentImageUser) ) return;
	}
	size_t Bytes = (size_t)BackW * BackH * 4;
	VkBuffer RB; VkDeviceSize RO;
	uint8_t* Mem = RingAlloc(Bytes, 16, RB, RO);
	Transition(Back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	VkBufferImageCopy R{};
	R.bufferOffset = RO;
	R.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	R.imageExtent = {(uint32_t)BackW, (uint32_t)BackH, 1};
	vkCmdCopyImageToBuffer(D.Cb(), Back.Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RB, 1, &R);
	Transition(Back, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	Flush(true);
	if( PresentFn )
	{
		// GL rows run bottom up, the picture goes out top down.
		std::vector<uint8_t> Flip(Bytes);
		for( int Y = 0; Y < BackH; Y++ )
			memcpy(&Flip[(size_t)Y * BackW * 4], Mem + (size_t)(BackH - 1 - Y) * BackW * 4, (size_t)BackW * 4);
		PresentFn(Flip.data(), BackW, BackH, BackW * 4, PresentUser);
	}
}

int glesvk_ExtensionSupported(const char* Name)
{
	if( !glesvk_Init() ) return 0;
	static const char* Always[] = {"GL_OES_draw_elements_base_vertex", "GL_EXT_draw_elements_base_vertex", "GL_KHR_parallel_shader_compile", nullptr};
	for( const char** E = Always; *E; E++ ) if( !strcmp(Name, *E) ) return 1;
	if( !strcmp(Name, "GL_EXT_texture_compression_s3tc") || !strcmp(Name, "GL_EXT_texture_compression_dxt1") ) return D.SupportsBC;
	if( !strcmp(Name, "GL_EXT_texture_filter_anisotropic") ) return D.SupportsAniso;
	if( !strcmp(Name, "GL_EXT_color_buffer_float") ) return D.SupportsFloatTargets;
	return 0;
}

// =========================================================================================================
// GL entry points
// =========================================================================================================

GLF(GLenum) glGetError(void) { GLenum E = LastError; LastError = GL_NO_ERROR; return E; }

static const std::vector<const char*>& Extensions()
{
	static std::vector<const char*> L;
	if( L.empty() )
	{
		L = {"GL_OES_element_index_uint", "GL_OES_rgb8_rgba8", "GL_OES_depth24", "GL_OES_texture_npot", "GL_EXT_texture_format_BGRA8888"};
		if( D.SupportsAniso ) L.push_back("GL_EXT_texture_filter_anisotropic");
		if( D.SupportsBC ) L.push_back("GL_EXT_texture_compression_s3tc");
	}
	return L;
}
GLF(const GLubyte*) glGetStringi(GLenum Name, GLuint I)
{
	return (const GLubyte*)(Name == GL_EXTENSIONS && I < Extensions().size() ? Extensions()[I] : "");
}

GLF(const GLubyte*) glGetString(GLenum Name)
{
	static std::string Renderer;
	if( Renderer.empty() ) Renderer = "GLESVK (" + D.DeviceName + ")";
	switch( Name )
	{
	case GL_VENDOR: return (const GLubyte*)"GLES-PS5-GPU";
	case GL_EXTENSIONS: return (const GLubyte*)"";
	case GL_RENDERER: return (const GLubyte*)Renderer.c_str();
	case GL_VERSION: return (const GLubyte*)"OpenGL ES 3.0 GLESVK";
	case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte*)"OpenGL ES GLSL ES 3.00";
	}
	return (const GLubyte*)"";
}

GLF(void) glGetIntegerv(GLenum Name, GLint* V)
{
	switch( Name )
	{
	case GL_MAX_TEXTURE_SIZE: *V = (GLint)D.Props.limits.maxImageDimension2D; break;
	case GL_MAX_ARRAY_TEXTURE_LAYERS: *V = (GLint)D.Props.limits.maxImageArrayLayers; break;
	case GL_MAX_SAMPLES: *V = 0; break;	// no multisampling yet
	case GL_NUM_PROGRAM_BINARY_FORMATS: *V = 0; break;
	case GL_MAJOR_VERSION: *V = 3; break;
	case GL_MINOR_VERSION: *V = 0; break;
	case GL_NUM_EXTENSIONS: *V = (GLint)Extensions().size(); break;
	case GL_MAX_RENDERBUFFER_SIZE: *V = (GLint)D.Props.limits.maxImageDimension2D; break;
	case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: *V = 16; break;
	case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: *V = 32; break;
	case GL_MAX_VERTEX_ATTRIBS: *V = 16; break;
	case GL_MAX_VERTEX_UNIFORM_VECTORS: case GL_MAX_FRAGMENT_UNIFORM_VECTORS: *V = 1024; break;
	case GL_MAX_VARYING_VECTORS: *V = 16; break;
	default: *V = 0;
	}
}

GLF(void) glGetFloatv(GLenum Name, GLfloat* V)
{
	if( Name == GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT ) *V = D.SupportsAniso ? D.Props.limits.maxSamplerAnisotropy : 1.f;
	else *V = 0.f;
}

GLF(void) glPixelStorei(GLenum Name, GLint V) {
	if( Name == GL_UNPACK_ALIGNMENT ) S.UnpackAlign = V;
	else if( Name == GL_PACK_ALIGNMENT ) S.PackAlign = V;
	else if( Name == GL_PACK_ROW_LENGTH ) S.PackRowLength = V;
}

// ---- enables and fixed state ---------------------------------------------------------------------------

static void SetCap(GLenum Cap, bool On)
{
	switch( Cap )
	{
	case GL_BLEND: S.Blend = On; break;
	case GL_CULL_FACE: S.Cull = On; break;
	case GL_DEPTH_TEST: S.DepthTest = On; break;
	case GL_SCISSOR_TEST: S.Scissor = On; break;
	case GL_POLYGON_OFFSET_FILL: S.PolyOffset = On; break;
	}
}
GLF(void) glEnable(GLenum Cap) { SetCap(Cap, true); }
GLF(void) glDisable(GLenum Cap) { SetCap(Cap, false); }
GLF(void) glBlendFunc(GLenum Src, GLenum Dst) { S.SrcRGB = S.SrcA = Src; S.DstRGB = S.DstA = Dst; }
GLF(void) glBlendFuncSeparate(GLenum SrcRGB, GLenum DstRGB, GLenum SrcA, GLenum DstA) { S.SrcRGB = SrcRGB; S.DstRGB = DstRGB; S.SrcA = SrcA; S.DstA = DstA; }
GLF(void) glDepthFunc(GLenum F) { S.DepthFunc = F; }
GLF(void) glDepthMask(GLboolean M) { S.DepthMask = M != 0; }
GLF(void) glDepthRangef(GLfloat N, GLfloat F) { S.DepthNear = N; S.DepthFar = F; }
GLF(void) glCullFace(GLenum M) { S.CullFace = M; }
GLF(void) glColorMask(GLboolean R, GLboolean G, GLboolean B, GLboolean A) { S.ColorMask[0] = R; S.ColorMask[1] = G; S.ColorMask[2] = B; S.ColorMask[3] = A; }
GLF(void) glPolygonOffset(GLfloat Factor, GLfloat Units) { S.PolyFactor = Factor; S.PolyUnits = Units; }
GLF(void) glViewport(GLint X, GLint Y, GLsizei W, GLsizei H) { S.Viewport[0] = X; S.Viewport[1] = Y; S.Viewport[2] = W; S.Viewport[3] = H; S.ViewportSet = true; }
GLF(void) glScissor(GLint X, GLint Y, GLsizei W, GLsizei H) { S.ScissorRect[0] = X; S.ScissorRect[1] = Y; S.ScissorRect[2] = W; S.ScissorRect[3] = H; S.ScissorSet = true; }
GLF(void) glClearColor(GLfloat R, GLfloat G, GLfloat B, GLfloat A) { S.ClearColor[0] = R; S.ClearColor[1] = G; S.ClearColor[2] = B; S.ClearColor[3] = A; }
GLF(void) glClearDepthf(GLfloat D_) { S.ClearDepth = D_; }

GLF(void) glVertexAttrib4f(GLuint I, GLfloat X, GLfloat Y, GLfloat Z, GLfloat W)
{
	if( I < 16 ) { S.AttribConst[I][0] = X; S.AttribConst[I][1] = Y; S.AttribConst[I][2] = Z; S.AttribConst[I][3] = W; }
}

// ---- clears -----------------------------------------------------------------------------------------------

static void ClearRect(VkClearRect& R, const Targets& T)
{
	R.layerCount = 1; R.baseArrayLayer = 0;
	R.rect = {{0, 0}, {(uint32_t)T.W, (uint32_t)T.H}};
	if( S.Scissor && S.ScissorSet )
	{
		int X0 = std::max(S.ScissorRect[0], 0), Y0 = std::max(S.ScissorRect[1], 0);
		int X1 = std::min(S.ScissorRect[0] + S.ScissorRect[2], T.W), Y1 = std::min(S.ScissorRect[1] + S.ScissorRect[3], T.H);
		R.rect = {{X0, Y0}, {(uint32_t)std::max(X1 - X0, 0), (uint32_t)std::max(Y1 - Y0, 0)}};
	}
}

GLF(void) glClear(GLbitfield Mask)
{
	Targets T = CurrentTargets(S.DrawFB);
	if( !T.Valid ) return;
	EnsurePass(T);
	Framebuffer* FB = S.DrawFB ? Framebuffers.Get(S.DrawFB) : nullptr;
	VkClearAttachment A[5]; int N = 0;
	if( Mask & GL_COLOR_BUFFER_BIT )
		for( int i = 0; i < T.NumColor; i++ )
		{
			if( S.DrawFB && !(FB && FB->DrawBuf[i] == GL_COLOR_ATTACHMENT0 + i) ) continue;
			A[N] = {};
			A[N].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; A[N].colorAttachment = i;
			memcpy(A[N].clearValue.color.float32, S.ClearColor, 16);
			N++;
		}
	if( (Mask & GL_DEPTH_BUFFER_BIT) && T.Depth )
	{
		A[N] = {};
		A[N].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		A[N].clearValue.depthStencil = {S.ClearDepth, 0};
		N++;
	}
	if( !N ) return;
	VkClearRect R;
	ClearRect(R, T);
	if( R.rect.extent.width && R.rect.extent.height ) vkCmdClearAttachments(D.Cb(), N, A, 1, &R);
}

GLF(void) glClearBufferfv(GLenum Buffer_, GLint DrawBuffer, const GLfloat* V)
{
	if( Buffer_ != GL_COLOR ) return;
	Targets T = CurrentTargets(S.DrawFB);
	if( !T.Valid || DrawBuffer >= T.NumColor ) return;
	EnsurePass(T);
	VkClearAttachment A{};
	A.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; A.colorAttachment = DrawBuffer;
	memcpy(A.clearValue.color.float32, V, 16);
	VkClearRect R;
	ClearRect(R, T);
	if( R.rect.extent.width && R.rect.extent.height ) vkCmdClearAttachments(D.Cb(), 1, &A, 1, &R);
}

// ---- buffers ----------------------------------------------------------------------------------------------

GLF(void) glGenBuffers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Buffers.Gen(); }
GLF(void) glDeleteBuffers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
	{
		Buffer* B = Buffers.Get(Ids[i]);
		if( !B ) continue;
		Alloc A = B->A;
		if( A.Valid() ) Retire([A]() { D.BufHeap.Release(A); });
		if( S.ArrayBuf == Ids[i] ) S.ArrayBuf = 0;
		if( S.UniformBuf == Ids[i] ) S.UniformBuf = 0;
		if( S.PackBuf == Ids[i] ) S.PackBuf = 0;
		if( DefaultVAO.Elem == Ids[i] ) DefaultVAO.Elem = 0;
		for( GLuint v = 1; v < VAOs.V.size(); v++ ) if( VAOs.V[v] && VAOs.V[v]->Elem == Ids[i] ) VAOs.V[v]->Elem = 0;
		Buffers.Del(Ids[i]);
	}
}
GLF(void) glBindBuffer(GLenum Target, GLuint Id)
{
	if( Id && !Buffers.Get(Id) ) return;
	if( Target == GL_ARRAY_BUFFER ) S.ArrayBuf = Id;
	else if( Target == GL_ELEMENT_ARRAY_BUFFER ) CurVAO().Elem = Id;
	else if( Target == GL_UNIFORM_BUFFER ) S.UniformBuf = Id;
	else if( Target == GL_PIXEL_PACK_BUFFER ) S.PackBuf = Id;
}
GLF(void) glBindBufferBase(GLenum Target, GLuint Index, GLuint Id)
{
	if( Target == GL_UNIFORM_BUFFER && Index < 16 ) { S.Ubo[Index] = {Id, 0, 0}; S.UniformBuf = Id; }
}
GLF(void) glBufferData(GLenum Target, GLsizeiptr Size, const void* Data, GLenum Usage)
{
	ProfScope Prof(ProfBuf);
	(void)Usage;
	Buffer* B = BoundBuffer(Target);
	if( !B ) return;
	if( !B->A.Valid() || B->Size != (VkDeviceSize)Size || InFlight(*B) )
		NewBufferStore(*B, Size, false);
	if( Data && Size ) memcpy(D.BufHeap.Ptr(B->A), Data, Size);
}
GLF(void) glBufferSubData(GLenum Target, GLintptr Offset, GLsizeiptr Size, const void* Data)
{
	ProfScope Prof(ProfBuf);
	Buffer* B = BoundBuffer(Target);
	if( !B || !B->A.Valid() ) return;
	// Draws already recorded read the old bytes when they run: write into a copy.
	if( InFlight(*B) ) NewBufferStore(*B, B->Size, true);
	memcpy(D.BufHeap.Ptr(B->A) + Offset, Data, Size);
}
GLF(void*) glMapBufferRange(GLenum Target, GLintptr Offset, GLsizeiptr Length, GLbitfield Access)
{
	(void)Length;
	Buffer* B = BoundBuffer(Target);
	if( !B || !B->A.Valid() ) return nullptr;
	if( !(Access & GL_MAP_UNSYNCHRONIZED_BIT) && InFlight(*B) )
		NewBufferStore(*B, B->Size, !(Access & GL_MAP_INVALIDATE_BUFFER_BIT));
	return D.BufHeap.Ptr(B->A) + Offset;
}
GLF(GLboolean) glUnmapBuffer(GLenum) { return GL_TRUE; }

// ---- vertex arrays ----------------------------------------------------------------------------------------

GLF(void) glGenVertexArrays(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = VAOs.Gen(); }
GLF(void) glDeleteVertexArrays(GLsizei N, const GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) { if( S.VAO == Ids[i] ) S.VAO = 0; VAOs.Del(Ids[i]); } }
GLF(void) glBindVertexArray(GLuint Id) { S.VAO = VAOs.Get(Id) ? Id : 0; }
GLF(void) glEnableVertexAttribArray(GLuint I) { if( I < 16 ) CurVAO().A[I].Enabled = true; }
GLF(void) glDisableVertexAttribArray(GLuint I) { if( I < 16 ) CurVAO().A[I].Enabled = false; }
GLF(void) glVertexAttribPointer(GLuint I, GLint Size, GLenum Type, GLboolean Norm, GLsizei Stride, const void* Ptr)
{
	if( I >= 16 ) return;
	VAttrib& A = CurVAO().A[I];
	A.Integer = false; A.Buf = S.ArrayBuf; A.Size = Size; A.Type = Type; A.Norm = Norm != 0; A.Stride = Stride; A.Offset = (uintptr_t)Ptr;
}
GLF(void) glVertexAttribDivisor(GLuint I, GLuint Div) { if( I < 16 ) CurVAO().A[I].Divisor = Div; }

// ---- textures ---------------------------------------------------------------------------------------------

GLF(void) glGenTextures(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Textures.Gen(); }
GLF(void) glDeleteTextures(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
	{
		Texture* T = Textures.Get(Ids[i]);
		if( !T ) continue;
		DestroyImage(T->Img);
		for( int u = 0; u < 32; u++ ) { if( S.Tex2D[u] == Ids[i] ) S.Tex2D[u] = 0; if( S.TexArr[u] == Ids[i] ) S.TexArr[u] = 0; if( S.TexCube[u] == Ids[i] ) S.TexCube[u] = 0; }
		for( GLuint F = 1; F < Framebuffers.V.size(); F++ )
			if( Framebuffer* Fb = Framebuffers.Get(F) )
			{
				for( Attachment& A : Fb->Color ) if( A.Kind == 1 && A.Id == Ids[i] ) A = Attachment();
				if( Fb->Depth.Kind == 1 && Fb->Depth.Id == Ids[i] ) Fb->Depth = Attachment();
			}
		Textures.Del(Ids[i]);
	}
}
GLF(void) glActiveTexture(GLenum Unit) { S.Unit = std::min<int>(Unit - GL_TEXTURE0, 31); }
GLF(void) glBindTexture(GLenum Target, GLuint Id)
{
	if( Id )
	{
		Texture* T = Textures.Get(Id);
		if( !T ) return;
		if( !T->Target ) T->Target = Target;
	}
	if( Target == GL_TEXTURE_2D ) S.Tex2D[S.Unit] = Id;
	else if( Target == GL_TEXTURE_CUBE_MAP ) S.TexCube[S.Unit] = Id;
	else if( Target == GL_TEXTURE_2D_ARRAY ) S.TexArr[S.Unit] = Id;
}

static Texture* CurTexture(GLenum Target)
{
	return Textures.Get(Target == GL_TEXTURE_CUBE_MAP ? S.TexCube[S.Unit] : Target == GL_TEXTURE_2D_ARRAY ? S.TexArr[S.Unit] : S.Tex2D[S.Unit]);
}

static void ApplyParam(SamplerParams& P, GLenum Name, GLfloat V)
{
	switch( Name )
	{
	case GL_TEXTURE_MIN_FILTER: P.MinF = (GLenum)V; break;
	case GL_TEXTURE_MAG_FILTER: P.MagF = (GLenum)V; break;
	case GL_TEXTURE_WRAP_S: P.WrapS = (GLenum)V; break;
	case GL_TEXTURE_WRAP_T: P.WrapT = (GLenum)V; break;
	case GL_TEXTURE_WRAP_R: P.WrapR = (GLenum)V; break;
	case GL_TEXTURE_MAX_ANISOTROPY_EXT: P.Aniso = V; break;
	}
}
GLF(void) glTexParameteri(GLenum Target, GLenum Name, GLint V) { if( Texture* T = CurTexture(Target) ) ApplyParam(T->P, Name, (float)V); }
GLF(void) glTexParameterf(GLenum Target, GLenum Name, GLfloat V) { if( Texture* T = CurTexture(Target) ) ApplyParam(T->P, Name, V); }

GLF(void) glTexStorage2D(GLenum Target, GLsizei Levels, GLenum IFormat, GLsizei W, GLsizei H)
{
	Texture* T = CurTexture(Target);
	if( !T ) return;
	VkFormat F = FormatOf(IFormat);
	if( F == VK_FORMAT_UNDEFINED ) { Logf("glTexStorage2D: unsupported format 0x%x", IFormat); LastError = GL_INVALID_ENUM; return; }
	if( T->Has ) DestroyImage(T->Img), T->Img = Image();
	bool Cube = Target == GL_TEXTURE_CUBE_MAP;
	bool Depth = F == VK_FORMAT_D32_SFLOAT;
	VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if( Depth ) U |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	else if( !IsCompressed(F) ) U |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if( !CreateImage(T->Img, F, W, H, Levels, Cube ? 6 : 1, Cube, U) ) { LastError = GL_OUT_OF_MEMORY; return; }
	T->Has = true; T->IFormat = IFormat;
}

static void TexUpload(GLenum Face, GLint Level, GLint X, GLint Y, GLsizei W, GLsizei H, GLenum Format, GLenum Type, const void* Data, size_t CompressedSize)
{
	GLenum Target = (Face >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && Face <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
	Texture* T = CurTexture(Target);
	if( !T || !T->Has || !Data ) return;
	int Layer = Target == GL_TEXTURE_CUBE_MAP ? (int)(Face - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
	VkFormat F = T->Img.Format;
	if( CompressedSize )
	{
		UploadImageData(T->Img, Layer, Level, X, Y, W, H, Data, CompressedSize);
		return;
	}
	size_t Texel = TexelBytes(Format, Type);
	size_t SrcRow = ((size_t)W * Texel + S.UnpackAlign - 1) / S.UnpackAlign * S.UnpackAlign;
	std::vector<uint8_t> Packed;
	const uint8_t* Src = (const uint8_t*)Data;
	if( SrcRow != (size_t)W * Texel )
	{
		Packed.resize((size_t)W * Texel * H);
		for( int r = 0; r < H; r++ ) memcpy(&Packed[(size_t)r * W * Texel], Src + r * SrcRow, (size_t)W * Texel);
		Src = Packed.data();
	}
	if( F == VK_FORMAT_R16_SFLOAT && Type == GL_FLOAT )
	{
		std::vector<uint16_t> Half((size_t)W * H);
		const float* Fl = (const float*)Src;
		for( size_t i = 0; i < Half.size(); i++ ) Half[i] = FloatToHalf(Fl[i]);
		UploadImageData(T->Img, Layer, Level, X, Y, W, H, Half.data(), Half.size() * 2);
		return;
	}
	if( F == VK_FORMAT_R16G16B16A16_SFLOAT && Type == GL_FLOAT )
	{
		std::vector<uint16_t> Half((size_t)W * H * 4);
		const float* Fl = (const float*)Src;
		for( size_t i = 0; i < Half.size(); i++ ) Half[i] = FloatToHalf(Fl[i]);
		UploadImageData(T->Img, Layer, Level, X, Y, W, H, Half.data(), Half.size() * 2);
		return;
	}
	UploadImageData(T->Img, Layer, Level, X, Y, W, H, Src, (size_t)W * Texel * H);
}

GLF(void) glTexSubImage2D(GLenum Target, GLint Level, GLint X, GLint Y, GLsizei W, GLsizei H, GLenum Format, GLenum Type, const void* Data)
{
	ProfScope Prof(ProfTex);
	TexUpload(Target, Level, X, Y, W, H, Format, Type, Data, 0);
}
GLF(void) glCompressedTexSubImage2D(GLenum Target, GLint Level, GLint X, GLint Y, GLsizei W, GLsizei H, GLenum, GLsizei Size, const void* Data)
{
	ProfScope Prof(ProfTex);
	TexUpload(Target, Level, X, Y, W, H, 0, 0, Data, (size_t)Size);
}

// ---- samplers ---------------------------------------------------------------------------------------------

GLF(void) glGenSamplers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Samplers.Gen(); }
GLF(void) glDeleteSamplers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ ) { for( int u = 0; u < 32; u++ ) if( S.Samp[u] == Ids[i] ) S.Samp[u] = 0; Samplers.Del(Ids[i]); }
}
GLF(void) glBindSampler(GLuint Unit, GLuint Id) { if( Unit < 32 ) S.Samp[Unit] = Id; }
GLF(void) glSamplerParameteri(GLuint Id, GLenum Name, GLint V) { if( SamplerObj* O = Samplers.Get(Id) ) ApplyParam(O->P, Name, (float)V); }
GLF(void) glSamplerParameterf(GLuint Id, GLenum Name, GLfloat V) { if( SamplerObj* O = Samplers.Get(Id) ) ApplyParam(O->P, Name, V); }

// ---- renderbuffers and framebuffers -----------------------------------------------------------------------

GLF(void) glGenRenderbuffers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Renderbuffers.Gen(); }
GLF(void) glDeleteRenderbuffers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
		if( Renderbuffer* R = Renderbuffers.Get(Ids[i]) ) { DestroyImage(R->Img); Renderbuffers.Del(Ids[i]); }
}
GLF(void) glBindRenderbuffer(GLenum, GLuint Id) { S.RB = Id; }
GLF(void) glRenderbufferStorage(GLenum, GLenum IFormat, GLsizei W, GLsizei H)
{
	Renderbuffer* R = Renderbuffers.Get(S.RB);
	if( !R ) return;
	VkFormat F = FormatOf(IFormat);
	if( F == VK_FORMAT_UNDEFINED ) { LastError = GL_INVALID_ENUM; return; }
	if( R->Has ) DestroyImage(R->Img), R->Img = Image();
	VkImageUsageFlags U = F == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	if( !CreateImage(R->Img, F, W, H, 1, 1, false, U | VK_IMAGE_USAGE_SAMPLED_BIT) ) { LastError = GL_OUT_OF_MEMORY; return; }
	R->Has = true;
}
GLF(void) glRenderbufferStorageMultisample(GLenum Target, GLsizei, GLenum IFormat, GLsizei W, GLsizei H) { glRenderbufferStorage(Target, IFormat, W, H); }

GLF(void) glGenFramebuffers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Framebuffers.Gen(); }
GLF(void) glDeleteFramebuffers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
	{
		if( S.DrawFB == Ids[i] ) S.DrawFB = 0;
		if( S.ReadFB == Ids[i] ) S.ReadFB = 0;
		Framebuffers.Del(Ids[i]);
	}
}
GLF(void) glBindFramebuffer(GLenum Target, GLuint Id)
{
	if( Id && !Framebuffers.Get(Id) ) return;
	if( Target == GL_FRAMEBUFFER || Target == GL_DRAW_FRAMEBUFFER ) S.DrawFB = Id;
	if( Target == GL_FRAMEBUFFER || Target == GL_READ_FRAMEBUFFER ) S.ReadFB = Id;
}
static Framebuffer* TargetFB(GLenum Target) { return Framebuffers.Get(Target == GL_READ_FRAMEBUFFER ? S.ReadFB : S.DrawFB); }
static Attachment* SlotOf(Framebuffer* F, GLenum A)
{
	if( A >= GL_COLOR_ATTACHMENT0 && A < GL_COLOR_ATTACHMENT0 + 4 ) return &F->Color[A - GL_COLOR_ATTACHMENT0];
	if( A == GL_DEPTH_STENCIL_ATTACHMENT || A == GL_DEPTH_ATTACHMENT ) return &F->Depth;
	return nullptr;
}
GLF(void) glFramebufferTexture2D(GLenum Target, GLenum Att, GLenum, GLuint Tex, GLint)
{
	Framebuffer* F = TargetFB(Target);
	Attachment* A = F ? SlotOf(F, Att) : nullptr;
	if( A ) { A->Kind = Tex ? 1 : 0; A->Id = Tex; A->Layer = 0; }
}
GLF(void) glFramebufferRenderbuffer(GLenum Target, GLenum Att, GLenum, GLuint RB)
{
	Framebuffer* F = TargetFB(Target);
	Attachment* A = F ? SlotOf(F, Att) : nullptr;
	if( A ) { A->Kind = RB ? 2 : 0; A->Id = RB; }
}
GLF(GLenum) glCheckFramebufferStatus(GLenum Target)
{
	GLuint Id = Target == GL_READ_FRAMEBUFFER ? S.ReadFB : S.DrawFB;
	if( !Id ) return GL_FRAMEBUFFER_COMPLETE;
	Targets T = CurrentTargets(Id);
	return T.Valid ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
}
GLF(void) glDrawBuffers(GLsizei N, const GLenum* Bufs)
{
	Framebuffer* F = Framebuffers.Get(S.DrawFB);
	if( !F ) return;
	for( int i = 0; i < 4; i++ ) F->DrawBuf[i] = i < N ? Bufs[i] : GL_NONE;
}
GLF(void) glReadBuffer(GLenum B) { if( Framebuffer* F = Framebuffers.Get(S.ReadFB) ) F->ReadBuf = B; }
GLF(void) glInvalidateFramebuffer(GLenum, GLsizei, const GLenum*) {}

GLF(void) glFinish(void)
{
	if( !glesvk_Init() ) return;
	EndPass();
	Flush(true);
}

// Each level blitted from the one above it, the whole image in GENERAL meanwhile.
GLF(void) glGenerateMipmap(GLenum Target)
{
	Texture* T = CurTexture(Target);
	if( !T || !T->Has || T->Img.Levels < 2 || T->Img.Depth || IsCompressed(T->Img.Format) ) return;
	Image& I = T->Img;
	EndPass();
	Transition(I, VK_IMAGE_LAYOUT_GENERAL);
	for( int L = 1; L < I.Levels; L++ )
	{
		VkMemoryBarrier M{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
		M.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		M.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(D.Cb(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &M, 0, nullptr, 0, nullptr);
		VkImageBlit B{};
		B.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)L - 1, 0, (uint32_t)I.Layers};
		B.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)L, 0, (uint32_t)I.Layers};
		B.srcOffsets[1] = {std::max(1, I.Width >> (L - 1)), std::max(1, I.Height >> (L - 1)), 1};
		B.dstOffsets[1] = {std::max(1, I.Width >> L), std::max(1, I.Height >> L), 1};
		vkCmdBlitImage(D.Cb(), I.Img, VK_IMAGE_LAYOUT_GENERAL, I.Img, VK_IMAGE_LAYOUT_GENERAL, 1, &B, VK_FILTER_LINEAR);
	}
	T->P.MaxLevel = (float)(I.Levels - 1);
}

GLF(void) glBlitFramebuffer(GLint SX0, GLint SY0, GLint SX1, GLint SY1, GLint DX0, GLint DY0, GLint DX1, GLint DY1, GLbitfield Mask, GLenum Filter)
{
	Targets Src = CurrentTargets(S.ReadFB), Dst = CurrentTargets(S.DrawFB);
	if( !Src.Valid || !Dst.Valid ) return;
	EndPass();
	Framebuffer* RF = S.ReadFB ? Framebuffers.Get(S.ReadFB) : nullptr;
	int SrcIdx = RF ? (int)(RF->ReadBuf - GL_COLOR_ATTACHMENT0) : 0;
	if( (Mask & GL_COLOR_BUFFER_BIT) && SrcIdx >= 0 && SrcIdx < Src.NumColor && Dst.NumColor )
	{
		Image* SI = Src.Color[SrcIdx]; Image* DI = Dst.Color[0];
		Transition(*SI, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		Transition(*DI, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkImageBlit B{};
		B.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)Src.ColorLayer[SrcIdx], 1};
		B.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)Dst.ColorLayer[0], 1};
		B.srcOffsets[0] = {SX0, SY0, 0}; B.srcOffsets[1] = {SX1, SY1, 1};
		B.dstOffsets[0] = {DX0, DY0, 0}; B.dstOffsets[1] = {DX1, DY1, 1};
		vkCmdBlitImage(D.Cb(), SI->Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, DI->Img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &B, Filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
	}
	if( (Mask & GL_DEPTH_BUFFER_BIT) && Src.Depth && Dst.Depth )
	{
		Transition(*Src.Depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		Transition(*Dst.Depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkImageCopy C{};
		C.srcSubresource = C.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
		C.extent = {(uint32_t)std::min(Src.W, Dst.W), (uint32_t)std::min(Src.H, Dst.H), 1};
		vkCmdCopyImage(D.Cb(), Src.Depth->Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Dst.Depth->Img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &C);
	}
}

GLF(void) glReadPixels(GLint X, GLint Y, GLsizei W, GLsizei H, GLenum Format, GLenum Type, void* Out)
{
	const bool Depth = Format == GL_DEPTH_COMPONENT && Type == GL_FLOAT;
	const bool Rgb565 = Format == GL_RGB && Type == GL_UNSIGNED_SHORT_5_6_5;
	if( !Depth && !Rgb565 && (Format != GL_RGBA || Type != GL_UNSIGNED_BYTE) ) { LastError = GL_INVALID_ENUM; return; }
	Targets T = CurrentTargets(S.ReadFB);
	Framebuffer* RF = S.ReadFB ? Framebuffers.Get(S.ReadFB) : nullptr;
	int Idx = RF ? (int)(RF->ReadBuf - GL_COLOR_ATTACHMENT0) : 0;
	if( !T.Valid || W <= 0 || H <= 0 ) return;
	Image* I = Depth ? T.Depth : (Idx >= 0 && Idx < T.NumColor ? T.Color[Idx] : nullptr);
	if( !I || (!Depth && I->Format != VK_FORMAT_R8G8B8A8_UNORM) ) { LastError = GL_INVALID_OPERATION; return; }
	uint8_t* Dst = (uint8_t*)Out;
	if( S.PackBuf )
	{
		Buffer* PB = Buffers.Get(S.PackBuf);
		if( !PB || !PB->A.Valid() ) return;
		Dst = D.BufHeap.Ptr(PB->A) + (uintptr_t)Out;
	}
	// Only the part inside the image is copied.
	const int X0 = std::max(X, 0), Y0 = std::max(Y, 0), X1 = std::min(X + W, I->Width), Y1 = std::min(Y + H, I->Height);
	if( X1 <= X0 || Y1 <= Y0 ) return;
	const int CW = X1 - X0, CH = Y1 - Y0;
	EndPass();
	VkImageLayout Old = I->Layout;
	VkBuffer B; VkDeviceSize O;
	uint8_t* Mem = RingAlloc((size_t)CW * CH * 4, 16, B, O);
	Transition(*I, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	VkBufferImageCopy R{};
	R.bufferOffset = O;
	R.imageSubresource = {Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, Depth ? 0u : (uint32_t)T.ColorLayer[Idx], 1};
	R.imageOffset = {X0, Y0, 0};
	R.imageExtent = {(uint32_t)CW, (uint32_t)CH, 1};
	vkCmdCopyImageToBuffer(D.Cb(), I->Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, B, 1, &R);
	if( Old != VK_IMAGE_LAYOUT_UNDEFINED ) Transition(*I, Old);
	Flush(true);
	const size_t Px = Rgb565 ? 2 : 4;
	const size_t RowPx = S.PackRowLength > 0 ? (size_t)S.PackRowLength : (size_t)W;
	const size_t Row = (RowPx * Px + S.PackAlign - 1) / S.PackAlign * S.PackAlign;
	for( int y = 0; y < CH; y++ )
	{
		const uint8_t* In = Mem + (size_t)y * CW * 4;
		uint8_t* To = Dst + (size_t)(y + Y0 - Y) * Row + (size_t)(X0 - X) * Px;
		if( Rgb565 )
			for( int x = 0; x < CW; x++, In += 4 )
			{
				uint16_t V = (uint16_t)((In[0] >> 3) << 11 | (In[1] >> 2) << 5 | (In[2] >> 3));
				memcpy(To + x * 2, &V, 2);
			}
		else
			memcpy(To, In, (size_t)CW * 4);
	}
}

// ---- shaders and programs ---------------------------------------------------------------------------------

GLF(GLuint) glCreateShader(GLenum Type) { GLuint Id = Shaders.Gen(); Shaders.Get(Id)->Type = Type; return Id; }
GLF(void) glDeleteShader(GLuint Id) { Shaders.Del(Id); }
GLF(void) glShaderSource(GLuint Id, GLsizei Count, const GLchar* const* Str, const GLint* Len)
{
	ShaderObj* S_ = Shaders.Get(Id);
	if( !S_ ) return;
	S_->Source.clear();
	for( GLsizei i = 0; i < Count; i++ )
	{
		if( Len && Len[i] >= 0 ) S_->Source.append(Str[i], Len[i]);
		else S_->Source.append(Str[i]);
	}
}
GLF(void) glCompileShader(GLuint) {}
GLF(void) glGetShaderiv(GLuint Id, GLenum Name, GLint* V)
{
	ShaderObj* S_ = Shaders.Get(Id);
	switch( Name )
	{
	case GL_COMPILE_STATUS: *V = S_ != nullptr; break;
	case GL_SHADER_SOURCE_LENGTH: *V = S_ ? (GLint)S_->Source.size() + 1 : 0; break;
	default: *V = 0;
	}
}
GLF(void) glGetShaderInfoLog(GLuint, GLsizei Max, GLsizei* Len, GLchar* Log) { if( Len ) *Len = 0; if( Max > 0 ) Log[0] = 0; }
GLF(void) glGetShaderSource(GLuint Id, GLsizei Max, GLsizei* Len, GLchar* Out)
{
	ShaderObj* S_ = Shaders.Get(Id);
	size_t N = S_ ? std::min<size_t>(S_->Source.size(), Max > 0 ? Max - 1 : 0) : 0;
	if( N ) memcpy(Out, S_->Source.data(), N);
	if( Max > 0 ) Out[N] = 0;
	if( Len ) *Len = (GLsizei)N;
}

GLF(GLuint) glCreateProgram(void) { GLuint Id = Programs.Gen(); Programs.Get(Id)->Id = (int)Id; return Id; }
GLF(void) glDeleteProgram(GLuint Id)
{
	if( S.Program == Id ) S.Program = 0;
	// Pipelines of the program stay in the cache, their key holds the id, which can come back: drop them.
	if( ProgramObj* P = Programs.Get(Id) )
		for( auto It = Pipelines.begin(); It != Pipelines.end(); )
		{
			PipelineKey K; memcpy(&K, It->first.data(), sizeof(K));
			if( K.Program == (uint64_t)P->Id ) { VkPipeline Pl = It->second; Retire([Pl]() { vkDestroyPipeline(D.Dev, Pl, nullptr); }); It = Pipelines.erase(It); }
			else ++It;
		}
	Programs.Del(Id);
}
GLF(void) glAttachShader(GLuint Prog, GLuint Sh)
{
	ProgramObj* P = Programs.Get(Prog); ShaderObj* X = Shaders.Get(Sh);
	if( !P || !X ) return;
	(X->Type == GL_VERTEX_SHADER ? P->VS : P->FS) = Sh;
}
GLF(void) glBindAttribLocation(GLuint Prog, GLuint I, const GLchar* Name) { if( ProgramObj* P = Programs.Get(Prog) ) P->Attribs[Name] = (int)I; }

GLF(void) glLinkProgram(GLuint Id)
{
	ProfScope Prof(ProfLink);
	ProgramObj* P = Programs.Get(Id);
	if( !P ) return;
	ShaderObj* V = Shaders.Get(P->VS); ShaderObj* F = Shaders.Get(P->FS);
	P->Linked = false;
	if( !V || !F ) { P->Log = "missing shader"; return; }
	Translation T;
	if( !TranslateProgram(V->Source, F->Source, P->Attribs, T) )
	{
		P->Log = T.Log;
		fprintf(stderr, "glesvk: link failed: %s\n", T.Log.substr(0, 3000).c_str());
		return;
	}
	P->T = T;
	VkShaderModuleCreateInfo MI{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	MI.codeSize = T.Vertex.size() * 4; MI.pCode = T.Vertex.data();
	VKC(vkCreateShaderModule(D.Dev, &MI, nullptr, &P->VSM));
	MI.codeSize = T.Fragment.size() * 4; MI.pCode = T.Fragment.data();
	VKC(vkCreateShaderModule(D.Dev, &MI, nullptr, &P->FSM));
	std::vector<VkDescriptorSetLayoutBinding> B;
	if( T.Layout.LooseSize ) B.push_back({0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
	for( auto& Bk : T.Layout.Blocks ) B.push_back({(uint32_t)Bk.Binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
	for( auto& U : T.Layout.Uniforms ) if( U.IsSampler() ) B.push_back({(uint32_t)U.Binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
	VkDescriptorSetLayoutCreateInfo LI{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	LI.bindingCount = (uint32_t)B.size(); LI.pBindings = B.data();
	VKC(vkCreateDescriptorSetLayout(D.Dev, &LI, nullptr, &P->DSL));
	VkPipelineLayoutCreateInfo PI{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	PI.setLayoutCount = 1; PI.pSetLayouts = &P->DSL;
	VKC(vkCreatePipelineLayout(D.Dev, &PI, nullptr, &P->PL));
	P->Loose.assign(std::max<uint32_t>(T.Layout.LooseSize, 16), 0);
	P->Unit.assign(T.Layout.Uniforms.size(), 0);
	P->LocUniform.assign(T.Layout.TotalLocations, -1);
	for( size_t i = 0; i < T.Layout.Uniforms.size(); i++ )
		for( int k = 0; k < T.Layout.Uniforms[i].Slots(); k++ ) P->LocUniform[T.Layout.Uniforms[i].FirstLocation + k] = (int)i;
	P->BlockPoint.assign(T.Layout.Blocks.size(), 0);
	P->LooseDirty = true;
	P->Linked = true;
	P->Log.clear();
}

GLF(void) glGetProgramiv(GLuint Id, GLenum Name, GLint* V)
{
	ProgramObj* P = Programs.Get(Id);
	switch( Name )
	{
	case GL_LINK_STATUS: *V = P && P->Linked; break;
	case GL_COMPLETION_STATUS_KHR: *V = 1; break;
	case GL_PROGRAM_BINARY_LENGTH: *V = 0; break;
	default: *V = 0;
	}
}
GLF(void) glGetProgramInfoLog(GLuint Id, GLsizei Max, GLsizei* Len, GLchar* Log)
{
	ProgramObj* P = Programs.Get(Id);
	size_t N = P ? std::min<size_t>(P->Log.size(), Max > 0 ? Max - 1 : 0) : 0;
	if( N ) memcpy(Log, P->Log.data(), N);
	if( Max > 0 ) Log[N] = 0;
	if( Len ) *Len = (GLsizei)N;
}
GLF(void) glProgramBinary(GLuint, GLenum, const void*, GLsizei) {}
GLF(void) glGetProgramBinary(GLuint, GLsizei, GLsizei* Len, GLenum* Format, void*) { if( Len ) *Len = 0; if( Format ) *Format = 0; }
GLF(void) glMaxShaderCompilerThreadsKHR(GLuint) {}
GLF(void) glUseProgram(GLuint Id) { S.Program = Id; }

GLF(GLint) glGetUniformLocation(GLuint Id, const GLchar* Name)
{
	ProgramObj* P = Programs.Get(Id);
	if( !P || !P->Linked ) return -1;
	std::string N = Name;
	int Elem = 0;
	size_t B = N.find('[');
	if( B != std::string::npos ) { Elem = atoi(N.c_str() + B + 1); N = N.substr(0, B); }
	for( const UniformInfo& U : P->T.Layout.Uniforms )
		if( U.Name == N && Elem < U.Slots() ) return U.FirstLocation + Elem;
	return -1;
}
GLF(GLuint) glGetUniformBlockIndex(GLuint Id, const GLchar* Name)
{
	ProgramObj* P = Programs.Get(Id);
	if( P && P->Linked )
		for( size_t i = 0; i < P->T.Layout.Blocks.size(); i++ ) if( P->T.Layout.Blocks[i].Name == Name ) return (GLuint)i;
	return GL_INVALID_INDEX;
}
GLF(void) glUniformBlockBinding(GLuint Id, GLuint Block, GLuint Point)
{
	ProgramObj* P = Programs.Get(Id);
	if( P && Block < P->BlockPoint.size() && Point < 16 ) P->BlockPoint[Block] = Point;
}

// Writes `Count` elements of `Comps` 32-bit components (or `Cols` columns of them) to the uniform at a location.
static void WriteUniform(GLint Loc, GLsizei Count, const void* Data, int Comps, int Cols)
{
	ProgramObj* P = Programs.Get(S.Program);
	if( !P || !P->Linked || Loc < 0 || Loc >= (GLint)P->LocUniform.size() ) return;
	int Ui = P->LocUniform[Loc];
	if( Ui < 0 ) return;
	const UniformInfo& U = P->T.Layout.Uniforms[Ui];
	int Elem = Loc - U.FirstLocation;
	if( U.IsSampler() ) { P->Unit[Ui] = *(const GLint*)Data; return; }
	const uint8_t* Src = (const uint8_t*)Data;
	uint32_t Stride = U.ArraySize ? U.ElementStride : (Cols > 1 ? 16u * Cols : 16u);
	for( int e = 0; e < Count && Elem + e < U.Slots(); e++ )
	{
		uint8_t* Dst = P->Loose.data() + U.Offset + (uint32_t)(Elem + e) * (U.ArraySize ? Stride : 0);
		if( Cols > 1 )
			for( int c = 0; c < Cols; c++ ) memcpy(Dst + c * 16, Src + (size_t)(e * Cols + c) * Comps * 4, (size_t)Comps * 4);
		else
			memcpy(Dst, Src + (size_t)e * Comps * 4, (size_t)Comps * 4);
	}
	P->LooseDirty = true;
}
GLF(void) glUniform1i(GLint L, GLint V) { WriteUniform(L, 1, &V, 1, 1); }
GLF(void) glUniform1ui(GLint L, GLuint V) { WriteUniform(L, 1, &V, 1, 1); }
GLF(void) glUniform1f(GLint L, GLfloat V) { WriteUniform(L, 1, &V, 1, 1); }
GLF(void) glUniform2f(GLint L, GLfloat X, GLfloat Y) { GLfloat V[2] = {X, Y}; WriteUniform(L, 1, V, 2, 1); }
GLF(void) glUniform4f(GLint L, GLfloat X, GLfloat Y, GLfloat Z, GLfloat W) { GLfloat V[4] = {X, Y, Z, W}; WriteUniform(L, 1, V, 4, 1); }
GLF(void) glUniform3fv(GLint L, GLsizei N, const GLfloat* V) { WriteUniform(L, N, V, 3, 1); }
GLF(void) glUniform4fv(GLint L, GLsizei N, const GLfloat* V) { WriteUniform(L, N, V, 4, 1); }
GLF(void) glUniform1fv(GLint L, GLsizei N, const GLfloat* V) { WriteUniform(L, N, V, 1, 1); }
GLF(void) glUniformMatrix3fv(GLint L, GLsizei N, GLboolean, const GLfloat* V) { WriteUniform(L, N, V, 3, 3); }
GLF(void) glUniformMatrix4fv(GLint L, GLsizei N, GLboolean, const GLfloat* V) { WriteUniform(L, N, V, 4, 4); }

// ---- draws ------------------------------------------------------------------------------------------------

GLF(void) glDrawArrays(GLenum Mode, GLint First, GLsizei Count) { DoDraw(Mode, Count, false, 0, 0, 1, 0, First); }
GLF(void) glDrawElements(GLenum Mode, GLsizei Count, GLenum Type, const void* Idx) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, 1, 0, 0); }
GLF(void) glDrawRangeElements(GLenum Mode, GLuint, GLuint, GLsizei Count, GLenum Type, const void* Idx) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, 1, 0, 0); }
GLF(void) glDrawElementsInstanced(GLenum Mode, GLsizei Count, GLenum Type, const void* Idx, GLsizei N) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, N, 0, 0); }
GLF(void) glDrawElementsBaseVertexOES(GLenum Mode, GLsizei Count, GLenum Type, const void* Idx, GLint Base) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, 1, Base, 0); }

// ---- sync -------------------------------------------------------------------------------------------------

GLF(GLsync) glFenceSync(GLenum, GLbitfield) { return (GLsync)1; }
GLF(GLenum) glClientWaitSync(GLsync, GLbitfield, GLuint64) { return GL_ALREADY_SIGNALED; }
GLF(void) glDeleteSync(GLsync) {}

static void* GWindow;
extern "C" void glesvk_SetWindow(void* Window) { GWindow = Window; }
extern "C" void* glesvk_GetWindow(void) { return GWindow; }

// ---- the older GL ES 2.0 style: front face, glTexImage2D and friends --------------------------------------

GLF(void) glFrontFace(GLenum Mode) { S.FrontFace = Mode; }
GLF(void) glDetachShader(GLuint, GLuint) {}
GLF(void) glUniform3f(GLint L, GLfloat X, GLfloat Y, GLfloat Z) { GLfloat V[3] = {X, Y, Z}; WriteUniform(L, 1, V, 3, 1); }
GLF(void) glVertexAttrib1f(GLuint I, GLfloat X) { glVertexAttrib4f(I, X, 0.f, 0.f, 1.f); }
GLF(void) glGetShaderPrecisionFormat(GLenum, GLenum, GLint* Range, GLint* Precision)
{
	if( Range ) Range[0] = Range[1] = 127;
	if( Precision ) *Precision = 23;
}
// Everything is stored as RGBA8 (or BGRA8). Level 0 creates the texture with a full mip chain; sampling is limited to the
// levels that were uploaded.
GLF(void) glTexImage2D(GLenum Target, GLint Level, GLint, GLsizei W, GLsizei H, GLint, GLenum Format, GLenum Type, const void* Data)
{
	ProfScope Prof(ProfTex);
	Texture* T = CurTexture(Target);
	if( !T || Target != GL_TEXTURE_2D || W <= 0 || H <= 0 ) return;
	if( (Format == GL_RED && Type == GL_UNSIGNED_BYTE) || (Format == GL_RG && Type == GL_UNSIGNED_BYTE) || Type == GL_HALF_FLOAT )
	{
		// kept in its own format: masks and half float targets (level 0 only)
		const VkFormat F = Type == GL_HALF_FLOAT ? VK_FORMAT_R16G16B16A16_SFLOAT : Format == GL_RG ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8_UNORM;
		const size_t Px = Type == GL_HALF_FLOAT ? 8 : Format == GL_RG ? 2 : 1;
		if( Level ) return;
		if( !T->Has || T->Img.Width != W || T->Img.Height != H || T->Img.Format != F )
		{
			if( T->Has ) DestroyImage(T->Img), T->Img = Image();
			const VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
			if( !CreateImage(T->Img, F, W, H, 1, 1, false, U) ) { LastError = GL_OUT_OF_MEMORY; T->Has = false; return; }
			T->Has = true; T->IFormat = F == VK_FORMAT_R8_UNORM ? GL_R8 : F == VK_FORMAT_R8G8_UNORM ? GL_RG8 : GL_RGBA16F; T->P.MaxLevel = 0.f;
		}
		std::vector<uint8_t> Px0((size_t)W * H * Px, 0);
		if( Data )
		{
			const size_t Row = ((size_t)W * Px + S.UnpackAlign - 1) / S.UnpackAlign * S.UnpackAlign;
			for( int y = 0; y < H; y++ ) memcpy(&Px0[(size_t)y * W * Px], (const uint8_t*)Data + (size_t)y * Row, (size_t)W * Px);
		}
		UploadImageData(T->Img, 0, 0, 0, 0, W, H, Px0.data(), Px0.size());
		return;
	}
	const bool Bgra = Format == 0x80E1;	// GL_BGRA_EXT
	const int Comps = (Format == GL_RGBA || Bgra) ? 4 : Format == GL_RGB ? 3 : Format == GL_LUMINANCE_ALPHA ? 2 : (Format == GL_LUMINANCE || Format == GL_ALPHA) ? 1 : 0;
	if( !Comps || Type != GL_UNSIGNED_BYTE ) { Logf("glTexImage2D: unsupported format 0x%x type 0x%x", Format, Type); LastError = GL_INVALID_ENUM; return; }
	const VkFormat F = Bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
	if( Level == 0 && (!T->Has || T->Img.Width != W || T->Img.Height != H || T->Img.Format != F) )
	{
		int Levels = 1;
		while( (std::max(W, H) >> Levels) > 0 ) Levels++;
		if( T->Has ) DestroyImage(T->Img), T->Img = Image();
		const VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		if( !CreateImage(T->Img, F, W, H, Levels, 1, false, U) ) { LastError = GL_OUT_OF_MEMORY; T->Has = false; return; }
		T->Has = true; T->IFormat = GL_RGBA8; T->P.MaxLevel = 0.f;
	}
	if( !T->Has || Level >= T->Img.Levels ) return;
	if( Level > T->P.MaxLevel ) T->P.MaxLevel = (float)Level;
	if( !Data ) { std::vector<uint8_t> Zero((size_t)W * H * 4, 0); UploadImageData(T->Img, 0, Level, 0, 0, W, H, Zero.data(), Zero.size()); return; }
	const size_t Row = ((size_t)W * Comps + S.UnpackAlign - 1) / S.UnpackAlign * S.UnpackAlign;
	if( Comps == 4 && Row == (size_t)W * 4 ) { UploadImageData(T->Img, 0, Level, 0, 0, W, H, Data, (size_t)W * H * 4); return; }
	std::vector<uint8_t> Out((size_t)W * H * 4);
	for( int y = 0; y < H; y++ )
	{
		const uint8_t* In = (const uint8_t*)Data + (size_t)y * Row;
		uint8_t* O = &Out[(size_t)y * W * 4];
		for( int x = 0; x < W; x++, In += Comps, O += 4 )
		{
			if( Comps == 4 ) { O[0] = In[0]; O[1] = In[1]; O[2] = In[2]; O[3] = In[3]; }
			else if( Comps == 3 ) { O[0] = In[0]; O[1] = In[1]; O[2] = In[2]; O[3] = 255; }
			else if( Comps == 2 ) { O[0] = O[1] = O[2] = In[0]; O[3] = In[1]; }
			else if( Format == GL_ALPHA ) { O[0] = O[1] = O[2] = 0; O[3] = In[0]; }
			else { O[0] = O[1] = O[2] = In[0]; O[3] = 255; }
		}
	}
	UploadImageData(T->Img, 0, Level, 0, 0, W, H, Out.data(), Out.size());
}

// ---- 2D arrays, integer attributes and a few desktop GL 3.3 calls ------------------------------------------

GLF(void) glTexStorage3D(GLenum Target, GLsizei Levels, GLenum IFormat, GLsizei W, GLsizei H, GLsizei Depth)
{
	Texture* T = CurTexture(Target);
	if( !T || Target != GL_TEXTURE_2D_ARRAY ) return;
	VkFormat F = FormatOf(IFormat);
	if( F == VK_FORMAT_UNDEFINED ) { Logf("glTexStorage3D: unsupported format 0x%x", IFormat); LastError = GL_INVALID_ENUM; return; }
	if( T->Has ) DestroyImage(T->Img), T->Img = Image();
	const VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	T->Img.Array = true;
	if( !CreateImage(T->Img, F, W, H, Levels, Depth, false, U) ) { LastError = GL_OUT_OF_MEMORY; T->Has = false; return; }
	T->Has = true; T->IFormat = IFormat;
}
GLF(void) glTexSubImage3D(GLenum Target, GLint Level, GLint X, GLint Y, GLint Z, GLsizei W, GLsizei H, GLsizei Depth, GLenum Format, GLenum Type, const void* Data)
{
	ProfScope Prof(ProfTex);
	Texture* T = CurTexture(Target);
	if( !T || !T->Has || !Data || Type != GL_UNSIGNED_BYTE || W <= 0 || H <= 0 ) return;
	const size_t Px = TexelBytes(Format, Type);
	const size_t Row = ((size_t)W * Px + S.UnpackAlign - 1) / S.UnpackAlign * S.UnpackAlign;
	std::vector<uint8_t> Packed((size_t)W * H * Px);
	for( int z = 0; z < Depth && Z + z < T->Img.Layers; z++ )
	{
		const uint8_t* Src = (const uint8_t*)Data + (size_t)z * Row * H;
		for( int y = 0; y < H; y++ ) memcpy(&Packed[(size_t)y * W * Px], Src + (size_t)y * Row, (size_t)W * Px);
		UploadImageData(T->Img, Z + z, Level, X, Y, W, H, Packed.data(), Packed.size());
	}
}
GLF(void) glFramebufferTextureLayer(GLenum Target, GLenum Att, GLuint Tex, GLint, GLint Layer)
{
	Framebuffer* F = TargetFB(Target);
	Attachment* A = F ? SlotOf(F, Att) : nullptr;
	if( A ) { A->Kind = Tex ? 1 : 0; A->Id = Tex; A->Layer = Layer; }
}
GLF(void) glVertexAttribIPointer(GLuint I, GLint Size, GLenum Type, GLsizei Stride, const void* Ptr)
{
	if( I >= 16 ) return;
	VAttrib& A = CurVAO().A[I];
	A.Integer = true; A.Norm = false; A.Buf = S.ArrayBuf; A.Size = Size; A.Type = Type; A.Stride = Stride; A.Offset = (uintptr_t)Ptr;
}
GLF(void) glUniform2i(GLint L, GLint X, GLint Y) { GLint V[2] = {X, Y}; WriteUniform(L, 1, V, 2, 1); }
GLF(void) glUniform4i(GLint L, GLint X, GLint Y, GLint Z, GLint W) { GLint V[4] = {X, Y, Z, W}; WriteUniform(L, 1, V, 4, 1); }
// There is no stencil: these are accepted and do nothing.
GLF(void) glStencilFunc(GLenum, GLint, GLuint) {}
GLF(void) glStencilOp(GLenum, GLenum, GLenum) {}
GLF(void) glStencilMask(GLuint) {}
GLF(void) glClearStencil(GLint) {}
GLF(void) glWaitSync(GLsync, GLbitfield, GLuint64) {}
GLF(void) glFlush(void) {}
extern "C" void glDrawBuffer(GLenum) {}


// ---- the loader's table: every entry point behind one lock, with GL state per thread -----------------------

namespace
{
// GL state is per context and each thread that draws has its own context: the state is swapped in on the
// thread's first call after another thread's. One lock over everything (one command buffer, one queue).
std::recursive_mutex GlLock;
GLState* Owner = nullptr;
struct Enter
{
	std::lock_guard<std::recursive_mutex> Guard{GlLock};
	Enter()
	{
		static thread_local GLState* Mine = nullptr;
		if( Mine && Mine == Owner ) return;
		if( !Mine )
		{
			Mine = new GLState();
			for( auto& A : Mine->AttribConst ) { A[0] = A[1] = A[2] = 0.f; A[3] = 1.f; }
			if( !Owner ) { Owner = Mine; return; }	// the first context: what Init set up stays
		}
		*Owner = S;
		S = *Mine;
		Owner = Mine;
	}
};

GLenum w_glGetError() { Enter E; return glGetError(); }
const GLubyte* w_glGetStringi(GLenum a0, GLuint a1) { Enter E; return glGetStringi(a0, a1); }
const GLubyte* w_glGetString(GLenum a0) { Enter E; return glGetString(a0); }
void w_glGetIntegerv(GLenum a0, GLint* a1) { Enter E; return glGetIntegerv(a0, a1); }
void w_glGetFloatv(GLenum a0, GLfloat* a1) { Enter E; return glGetFloatv(a0, a1); }
void w_glPixelStorei(GLenum a0, GLint a1) { Enter E; return glPixelStorei(a0, a1); }
void w_glEnable(GLenum a0) { Enter E; return glEnable(a0); }
void w_glDisable(GLenum a0) { Enter E; return glDisable(a0); }
void w_glBlendFunc(GLenum a0, GLenum a1) { Enter E; return glBlendFunc(a0, a1); }
void w_glBlendFuncSeparate(GLenum a0, GLenum a1, GLenum a2, GLenum a3) { Enter E; return glBlendFuncSeparate(a0, a1, a2, a3); }
void w_glDepthFunc(GLenum a0) { Enter E; return glDepthFunc(a0); }
void w_glDepthMask(GLboolean a0) { Enter E; return glDepthMask(a0); }
void w_glDepthRangef(GLfloat a0, GLfloat a1) { Enter E; return glDepthRangef(a0, a1); }
void w_glCullFace(GLenum a0) { Enter E; return glCullFace(a0); }
void w_glColorMask(GLboolean a0, GLboolean a1, GLboolean a2, GLboolean a3) { Enter E; return glColorMask(a0, a1, a2, a3); }
void w_glPolygonOffset(GLfloat a0, GLfloat a1) { Enter E; return glPolygonOffset(a0, a1); }
void w_glViewport(GLint a0, GLint a1, GLsizei a2, GLsizei a3) { Enter E; return glViewport(a0, a1, a2, a3); }
void w_glScissor(GLint a0, GLint a1, GLsizei a2, GLsizei a3) { Enter E; return glScissor(a0, a1, a2, a3); }
void w_glClearColor(GLfloat a0, GLfloat a1, GLfloat a2, GLfloat a3) { Enter E; return glClearColor(a0, a1, a2, a3); }
void w_glClearDepthf(GLfloat a0) { Enter E; return glClearDepthf(a0); }
void w_glVertexAttrib4f(GLuint a0, GLfloat a1, GLfloat a2, GLfloat a3, GLfloat a4) { Enter E; return glVertexAttrib4f(a0, a1, a2, a3, a4); }
void w_glClear(GLbitfield a0) { Enter E; return glClear(a0); }
void w_glClearBufferfv(GLenum a0, GLint a1, const GLfloat* a2) { Enter E; return glClearBufferfv(a0, a1, a2); }
void w_glGenBuffers(GLsizei a0, GLuint* a1) { Enter E; return glGenBuffers(a0, a1); }
void w_glDeleteBuffers(GLsizei a0, const GLuint* a1) { Enter E; return glDeleteBuffers(a0, a1); }
void w_glBindBuffer(GLenum a0, GLuint a1) { Enter E; return glBindBuffer(a0, a1); }
void w_glBindBufferBase(GLenum a0, GLuint a1, GLuint a2) { Enter E; return glBindBufferBase(a0, a1, a2); }
void w_glBufferData(GLenum a0, GLsizeiptr a1, const void* a2, GLenum a3) { Enter E; return glBufferData(a0, a1, a2, a3); }
void w_glBufferSubData(GLenum a0, GLintptr a1, GLsizeiptr a2, const void* a3) { Enter E; return glBufferSubData(a0, a1, a2, a3); }
void* w_glMapBufferRange(GLenum a0, GLintptr a1, GLsizeiptr a2, GLbitfield a3) { Enter E; return glMapBufferRange(a0, a1, a2, a3); }
GLboolean w_glUnmapBuffer(GLenum a0) { Enter E; return glUnmapBuffer(a0); }
void w_glGenVertexArrays(GLsizei a0, GLuint* a1) { Enter E; return glGenVertexArrays(a0, a1); }
void w_glDeleteVertexArrays(GLsizei a0, const GLuint* a1) { Enter E; return glDeleteVertexArrays(a0, a1); }
void w_glBindVertexArray(GLuint a0) { Enter E; return glBindVertexArray(a0); }
void w_glEnableVertexAttribArray(GLuint a0) { Enter E; return glEnableVertexAttribArray(a0); }
void w_glDisableVertexAttribArray(GLuint a0) { Enter E; return glDisableVertexAttribArray(a0); }
void w_glVertexAttribPointer(GLuint a0, GLint a1, GLenum a2, GLboolean a3, GLsizei a4, const void* a5) { Enter E; return glVertexAttribPointer(a0, a1, a2, a3, a4, a5); }
void w_glVertexAttribDivisor(GLuint a0, GLuint a1) { Enter E; return glVertexAttribDivisor(a0, a1); }
void w_glGenTextures(GLsizei a0, GLuint* a1) { Enter E; return glGenTextures(a0, a1); }
void w_glDeleteTextures(GLsizei a0, const GLuint* a1) { Enter E; return glDeleteTextures(a0, a1); }
void w_glActiveTexture(GLenum a0) { Enter E; return glActiveTexture(a0); }
void w_glBindTexture(GLenum a0, GLuint a1) { Enter E; return glBindTexture(a0, a1); }
void w_glTexParameteri(GLenum a0, GLenum a1, GLint a2) { Enter E; return glTexParameteri(a0, a1, a2); }
void w_glTexParameterf(GLenum a0, GLenum a1, GLfloat a2) { Enter E; return glTexParameterf(a0, a1, a2); }
void w_glTexStorage2D(GLenum a0, GLsizei a1, GLenum a2, GLsizei a3, GLsizei a4) { Enter E; return glTexStorage2D(a0, a1, a2, a3, a4); }
void w_glTexSubImage2D(GLenum a0, GLint a1, GLint a2, GLint a3, GLsizei a4, GLsizei a5, GLenum a6, GLenum a7, const void* a8) { Enter E; return glTexSubImage2D(a0, a1, a2, a3, a4, a5, a6, a7, a8); }
void w_glCompressedTexSubImage2D(GLenum a0, GLint a1, GLint a2, GLint a3, GLsizei a4, GLsizei a5, GLenum a6, GLsizei a7, const void* a8) { Enter E; return glCompressedTexSubImage2D(a0, a1, a2, a3, a4, a5, a6, a7, a8); }
void w_glGenSamplers(GLsizei a0, GLuint* a1) { Enter E; return glGenSamplers(a0, a1); }
void w_glDeleteSamplers(GLsizei a0, const GLuint* a1) { Enter E; return glDeleteSamplers(a0, a1); }
void w_glBindSampler(GLuint a0, GLuint a1) { Enter E; return glBindSampler(a0, a1); }
void w_glSamplerParameteri(GLuint a0, GLenum a1, GLint a2) { Enter E; return glSamplerParameteri(a0, a1, a2); }
void w_glSamplerParameterf(GLuint a0, GLenum a1, GLfloat a2) { Enter E; return glSamplerParameterf(a0, a1, a2); }
void w_glGenRenderbuffers(GLsizei a0, GLuint* a1) { Enter E; return glGenRenderbuffers(a0, a1); }
void w_glDeleteRenderbuffers(GLsizei a0, const GLuint* a1) { Enter E; return glDeleteRenderbuffers(a0, a1); }
void w_glBindRenderbuffer(GLenum a0, GLuint a1) { Enter E; return glBindRenderbuffer(a0, a1); }
void w_glRenderbufferStorage(GLenum a0, GLenum a1, GLsizei a2, GLsizei a3) { Enter E; return glRenderbufferStorage(a0, a1, a2, a3); }
void w_glRenderbufferStorageMultisample(GLenum a0, GLsizei a1, GLenum a2, GLsizei a3, GLsizei a4) { Enter E; return glRenderbufferStorageMultisample(a0, a1, a2, a3, a4); }
void w_glGenFramebuffers(GLsizei a0, GLuint* a1) { Enter E; return glGenFramebuffers(a0, a1); }
void w_glDeleteFramebuffers(GLsizei a0, const GLuint* a1) { Enter E; return glDeleteFramebuffers(a0, a1); }
void w_glBindFramebuffer(GLenum a0, GLuint a1) { Enter E; return glBindFramebuffer(a0, a1); }
void w_glFramebufferTexture2D(GLenum a0, GLenum a1, GLenum a2, GLuint a3, GLint a4) { Enter E; return glFramebufferTexture2D(a0, a1, a2, a3, a4); }
void w_glFramebufferRenderbuffer(GLenum a0, GLenum a1, GLenum a2, GLuint a3) { Enter E; return glFramebufferRenderbuffer(a0, a1, a2, a3); }
GLenum w_glCheckFramebufferStatus(GLenum a0) { Enter E; return glCheckFramebufferStatus(a0); }
void w_glDrawBuffers(GLsizei a0, const GLenum* a1) { Enter E; return glDrawBuffers(a0, a1); }
void w_glReadBuffer(GLenum a0) { Enter E; return glReadBuffer(a0); }
void w_glInvalidateFramebuffer(GLenum a0, GLsizei a1, const GLenum* a2) { Enter E; return glInvalidateFramebuffer(a0, a1, a2); }
void w_glFinish() { Enter E; return glFinish(); }
void w_glGenerateMipmap(GLenum a0) { Enter E; return glGenerateMipmap(a0); }
void w_glBlitFramebuffer(GLint a0, GLint a1, GLint a2, GLint a3, GLint a4, GLint a5, GLint a6, GLint a7, GLbitfield a8, GLenum a9) { Enter E; return glBlitFramebuffer(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9); }
void w_glReadPixels(GLint a0, GLint a1, GLsizei a2, GLsizei a3, GLenum a4, GLenum a5, void* a6) { Enter E; return glReadPixels(a0, a1, a2, a3, a4, a5, a6); }
GLuint w_glCreateShader(GLenum a0) { Enter E; return glCreateShader(a0); }
void w_glDeleteShader(GLuint a0) { Enter E; return glDeleteShader(a0); }
void w_glShaderSource(GLuint a0, GLsizei a1, const GLchar* const* a2, const GLint* a3) { Enter E; return glShaderSource(a0, a1, a2, a3); }
void w_glCompileShader(GLuint a0) { Enter E; return glCompileShader(a0); }
void w_glGetShaderiv(GLuint a0, GLenum a1, GLint* a2) { Enter E; return glGetShaderiv(a0, a1, a2); }
void w_glGetShaderInfoLog(GLuint a0, GLsizei a1, GLsizei* a2, GLchar* a3) { Enter E; return glGetShaderInfoLog(a0, a1, a2, a3); }
void w_glGetShaderSource(GLuint a0, GLsizei a1, GLsizei* a2, GLchar* a3) { Enter E; return glGetShaderSource(a0, a1, a2, a3); }
GLuint w_glCreateProgram() { Enter E; return glCreateProgram(); }
void w_glDeleteProgram(GLuint a0) { Enter E; return glDeleteProgram(a0); }
void w_glAttachShader(GLuint a0, GLuint a1) { Enter E; return glAttachShader(a0, a1); }
void w_glBindAttribLocation(GLuint a0, GLuint a1, const GLchar* a2) { Enter E; return glBindAttribLocation(a0, a1, a2); }
void w_glLinkProgram(GLuint a0) { Enter E; return glLinkProgram(a0); }
void w_glGetProgramiv(GLuint a0, GLenum a1, GLint* a2) { Enter E; return glGetProgramiv(a0, a1, a2); }
void w_glGetProgramInfoLog(GLuint a0, GLsizei a1, GLsizei* a2, GLchar* a3) { Enter E; return glGetProgramInfoLog(a0, a1, a2, a3); }
void w_glProgramBinary(GLuint a0, GLenum a1, const void* a2, GLsizei a3) { Enter E; return glProgramBinary(a0, a1, a2, a3); }
void w_glGetProgramBinary(GLuint a0, GLsizei a1, GLsizei* a2, GLenum* a3, void* a4) { Enter E; return glGetProgramBinary(a0, a1, a2, a3, a4); }
void w_glMaxShaderCompilerThreadsKHR(GLuint a0) { Enter E; return glMaxShaderCompilerThreadsKHR(a0); }
void w_glUseProgram(GLuint a0) { Enter E; return glUseProgram(a0); }
GLint w_glGetUniformLocation(GLuint a0, const GLchar* a1) { Enter E; return glGetUniformLocation(a0, a1); }
GLuint w_glGetUniformBlockIndex(GLuint a0, const GLchar* a1) { Enter E; return glGetUniformBlockIndex(a0, a1); }
void w_glUniformBlockBinding(GLuint a0, GLuint a1, GLuint a2) { Enter E; return glUniformBlockBinding(a0, a1, a2); }
void w_glUniform1i(GLint a0, GLint a1) { Enter E; return glUniform1i(a0, a1); }
void w_glUniform1ui(GLint a0, GLuint a1) { Enter E; return glUniform1ui(a0, a1); }
void w_glUniform1f(GLint a0, GLfloat a1) { Enter E; return glUniform1f(a0, a1); }
void w_glUniform2f(GLint a0, GLfloat a1, GLfloat a2) { Enter E; return glUniform2f(a0, a1, a2); }
void w_glUniform4f(GLint a0, GLfloat a1, GLfloat a2, GLfloat a3, GLfloat a4) { Enter E; return glUniform4f(a0, a1, a2, a3, a4); }
void w_glUniform3fv(GLint a0, GLsizei a1, const GLfloat* a2) { Enter E; return glUniform3fv(a0, a1, a2); }
void w_glUniform4fv(GLint a0, GLsizei a1, const GLfloat* a2) { Enter E; return glUniform4fv(a0, a1, a2); }
void w_glUniform1fv(GLint a0, GLsizei a1, const GLfloat* a2) { Enter E; return glUniform1fv(a0, a1, a2); }
void w_glUniformMatrix3fv(GLint a0, GLsizei a1, GLboolean a2, const GLfloat* a3) { Enter E; return glUniformMatrix3fv(a0, a1, a2, a3); }
void w_glUniformMatrix4fv(GLint a0, GLsizei a1, GLboolean a2, const GLfloat* a3) { Enter E; return glUniformMatrix4fv(a0, a1, a2, a3); }
void w_glDrawArrays(GLenum a0, GLint a1, GLsizei a2) { Enter E; return glDrawArrays(a0, a1, a2); }
void w_glDrawElements(GLenum a0, GLsizei a1, GLenum a2, const void* a3) { Enter E; return glDrawElements(a0, a1, a2, a3); }
void w_glDrawRangeElements(GLenum a0, GLuint a1, GLuint a2, GLsizei a3, GLenum a4, const void* a5) { Enter E; return glDrawRangeElements(a0, a1, a2, a3, a4, a5); }
void w_glDrawElementsInstanced(GLenum a0, GLsizei a1, GLenum a2, const void* a3, GLsizei a4) { Enter E; return glDrawElementsInstanced(a0, a1, a2, a3, a4); }
void w_glDrawElementsBaseVertexOES(GLenum a0, GLsizei a1, GLenum a2, const void* a3, GLint a4) { Enter E; return glDrawElementsBaseVertexOES(a0, a1, a2, a3, a4); }
GLsync w_glFenceSync(GLenum a0, GLbitfield a1) { Enter E; return glFenceSync(a0, a1); }
GLenum w_glClientWaitSync(GLsync a0, GLbitfield a1, GLuint64 a2) { Enter E; return glClientWaitSync(a0, a1, a2); }
void w_glDeleteSync(GLsync a0) { Enter E; return glDeleteSync(a0); }
void w_glFrontFace(GLenum a0) { Enter E; return glFrontFace(a0); }
void w_glDetachShader(GLuint a0, GLuint a1) { Enter E; return glDetachShader(a0, a1); }
void w_glUniform3f(GLint a0, GLfloat a1, GLfloat a2, GLfloat a3) { Enter E; return glUniform3f(a0, a1, a2, a3); }
void w_glVertexAttrib1f(GLuint a0, GLfloat a1) { Enter E; return glVertexAttrib1f(a0, a1); }
void w_glGetShaderPrecisionFormat(GLenum a0, GLenum a1, GLint* a2, GLint* a3) { Enter E; return glGetShaderPrecisionFormat(a0, a1, a2, a3); }
void w_glTexImage2D(GLenum a0, GLint a1, GLint a2, GLsizei a3, GLsizei a4, GLint a5, GLenum a6, GLenum a7, const void* a8) { Enter E; return glTexImage2D(a0, a1, a2, a3, a4, a5, a6, a7, a8); }
void w_glTexStorage3D(GLenum a0, GLsizei a1, GLenum a2, GLsizei a3, GLsizei a4, GLsizei a5) { Enter E; return glTexStorage3D(a0, a1, a2, a3, a4, a5); }
void w_glTexSubImage3D(GLenum a0, GLint a1, GLint a2, GLint a3, GLint a4, GLsizei a5, GLsizei a6, GLsizei a7, GLenum a8, GLenum a9, const void* a10) { Enter E; return glTexSubImage3D(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10); }
void w_glFramebufferTextureLayer(GLenum a0, GLenum a1, GLuint a2, GLint a3, GLint a4) { Enter E; return glFramebufferTextureLayer(a0, a1, a2, a3, a4); }
void w_glVertexAttribIPointer(GLuint a0, GLint a1, GLenum a2, GLsizei a3, const void* a4) { Enter E; return glVertexAttribIPointer(a0, a1, a2, a3, a4); }
void w_glUniform2i(GLint a0, GLint a1, GLint a2) { Enter E; return glUniform2i(a0, a1, a2); }
void w_glUniform4i(GLint a0, GLint a1, GLint a2, GLint a3, GLint a4) { Enter E; return glUniform4i(a0, a1, a2, a3, a4); }
void w_glStencilFunc(GLenum a0, GLint a1, GLuint a2) { Enter E; return glStencilFunc(a0, a1, a2); }
void w_glStencilOp(GLenum a0, GLenum a1, GLenum a2) { Enter E; return glStencilOp(a0, a1, a2); }
void w_glStencilMask(GLuint a0) { Enter E; return glStencilMask(a0); }
void w_glClearStencil(GLint a0) { Enter E; return glClearStencil(a0); }
void w_glWaitSync(GLsync a0, GLbitfield a1, GLuint64 a2) { Enter E; return glWaitSync(a0, a1, a2); }
void w_glFlush() { Enter E; return glFlush(); }
void w_glDrawBuffer(GLenum a0) { Enter E; return glDrawBuffer(a0); }
}  // namespace

void* glesvk_GetProcAddress(const char* Name)
{
	struct E { const char* N; void* F; };
	static const E Table[] = {
		{"glDrawElementsBaseVertexEXT", (void*)&w_glDrawElementsBaseVertexOES},
		{"glGetError", (void*)&w_glGetError},
		{"glGetStringi", (void*)&w_glGetStringi},
		{"glGetString", (void*)&w_glGetString},
		{"glGetIntegerv", (void*)&w_glGetIntegerv},
		{"glGetFloatv", (void*)&w_glGetFloatv},
		{"glPixelStorei", (void*)&w_glPixelStorei},
		{"glEnable", (void*)&w_glEnable},
		{"glDisable", (void*)&w_glDisable},
		{"glBlendFunc", (void*)&w_glBlendFunc},
		{"glBlendFuncSeparate", (void*)&w_glBlendFuncSeparate},
		{"glDepthFunc", (void*)&w_glDepthFunc},
		{"glDepthMask", (void*)&w_glDepthMask},
		{"glDepthRangef", (void*)&w_glDepthRangef},
		{"glCullFace", (void*)&w_glCullFace},
		{"glColorMask", (void*)&w_glColorMask},
		{"glPolygonOffset", (void*)&w_glPolygonOffset},
		{"glViewport", (void*)&w_glViewport},
		{"glScissor", (void*)&w_glScissor},
		{"glClearColor", (void*)&w_glClearColor},
		{"glClearDepthf", (void*)&w_glClearDepthf},
		{"glVertexAttrib4f", (void*)&w_glVertexAttrib4f},
		{"glClear", (void*)&w_glClear},
		{"glClearBufferfv", (void*)&w_glClearBufferfv},
		{"glGenBuffers", (void*)&w_glGenBuffers},
		{"glDeleteBuffers", (void*)&w_glDeleteBuffers},
		{"glBindBuffer", (void*)&w_glBindBuffer},
		{"glBindBufferBase", (void*)&w_glBindBufferBase},
		{"glBufferData", (void*)&w_glBufferData},
		{"glBufferSubData", (void*)&w_glBufferSubData},
		{"glMapBufferRange", (void*)&w_glMapBufferRange},
		{"glUnmapBuffer", (void*)&w_glUnmapBuffer},
		{"glGenVertexArrays", (void*)&w_glGenVertexArrays},
		{"glDeleteVertexArrays", (void*)&w_glDeleteVertexArrays},
		{"glBindVertexArray", (void*)&w_glBindVertexArray},
		{"glEnableVertexAttribArray", (void*)&w_glEnableVertexAttribArray},
		{"glDisableVertexAttribArray", (void*)&w_glDisableVertexAttribArray},
		{"glVertexAttribPointer", (void*)&w_glVertexAttribPointer},
		{"glVertexAttribDivisor", (void*)&w_glVertexAttribDivisor},
		{"glGenTextures", (void*)&w_glGenTextures},
		{"glDeleteTextures", (void*)&w_glDeleteTextures},
		{"glActiveTexture", (void*)&w_glActiveTexture},
		{"glBindTexture", (void*)&w_glBindTexture},
		{"glTexParameteri", (void*)&w_glTexParameteri},
		{"glTexParameterf", (void*)&w_glTexParameterf},
		{"glTexStorage2D", (void*)&w_glTexStorage2D},
		{"glTexSubImage2D", (void*)&w_glTexSubImage2D},
		{"glCompressedTexSubImage2D", (void*)&w_glCompressedTexSubImage2D},
		{"glGenSamplers", (void*)&w_glGenSamplers},
		{"glDeleteSamplers", (void*)&w_glDeleteSamplers},
		{"glBindSampler", (void*)&w_glBindSampler},
		{"glSamplerParameteri", (void*)&w_glSamplerParameteri},
		{"glSamplerParameterf", (void*)&w_glSamplerParameterf},
		{"glGenRenderbuffers", (void*)&w_glGenRenderbuffers},
		{"glDeleteRenderbuffers", (void*)&w_glDeleteRenderbuffers},
		{"glBindRenderbuffer", (void*)&w_glBindRenderbuffer},
		{"glRenderbufferStorage", (void*)&w_glRenderbufferStorage},
		{"glRenderbufferStorageMultisample", (void*)&w_glRenderbufferStorageMultisample},
		{"glGenFramebuffers", (void*)&w_glGenFramebuffers},
		{"glDeleteFramebuffers", (void*)&w_glDeleteFramebuffers},
		{"glBindFramebuffer", (void*)&w_glBindFramebuffer},
		{"glFramebufferTexture2D", (void*)&w_glFramebufferTexture2D},
		{"glFramebufferRenderbuffer", (void*)&w_glFramebufferRenderbuffer},
		{"glCheckFramebufferStatus", (void*)&w_glCheckFramebufferStatus},
		{"glDrawBuffers", (void*)&w_glDrawBuffers},
		{"glReadBuffer", (void*)&w_glReadBuffer},
		{"glInvalidateFramebuffer", (void*)&w_glInvalidateFramebuffer},
		{"glFinish", (void*)&w_glFinish},
		{"glGenerateMipmap", (void*)&w_glGenerateMipmap},
		{"glBlitFramebuffer", (void*)&w_glBlitFramebuffer},
		{"glReadPixels", (void*)&w_glReadPixels},
		{"glCreateShader", (void*)&w_glCreateShader},
		{"glDeleteShader", (void*)&w_glDeleteShader},
		{"glShaderSource", (void*)&w_glShaderSource},
		{"glCompileShader", (void*)&w_glCompileShader},
		{"glGetShaderiv", (void*)&w_glGetShaderiv},
		{"glGetShaderInfoLog", (void*)&w_glGetShaderInfoLog},
		{"glGetShaderSource", (void*)&w_glGetShaderSource},
		{"glCreateProgram", (void*)&w_glCreateProgram},
		{"glDeleteProgram", (void*)&w_glDeleteProgram},
		{"glAttachShader", (void*)&w_glAttachShader},
		{"glBindAttribLocation", (void*)&w_glBindAttribLocation},
		{"glLinkProgram", (void*)&w_glLinkProgram},
		{"glGetProgramiv", (void*)&w_glGetProgramiv},
		{"glGetProgramInfoLog", (void*)&w_glGetProgramInfoLog},
		{"glProgramBinary", (void*)&w_glProgramBinary},
		{"glGetProgramBinary", (void*)&w_glGetProgramBinary},
		{"glMaxShaderCompilerThreadsKHR", (void*)&w_glMaxShaderCompilerThreadsKHR},
		{"glUseProgram", (void*)&w_glUseProgram},
		{"glGetUniformLocation", (void*)&w_glGetUniformLocation},
		{"glGetUniformBlockIndex", (void*)&w_glGetUniformBlockIndex},
		{"glUniformBlockBinding", (void*)&w_glUniformBlockBinding},
		{"glUniform1i", (void*)&w_glUniform1i},
		{"glUniform1ui", (void*)&w_glUniform1ui},
		{"glUniform1f", (void*)&w_glUniform1f},
		{"glUniform2f", (void*)&w_glUniform2f},
		{"glUniform4f", (void*)&w_glUniform4f},
		{"glUniform3fv", (void*)&w_glUniform3fv},
		{"glUniform4fv", (void*)&w_glUniform4fv},
		{"glUniform1fv", (void*)&w_glUniform1fv},
		{"glUniformMatrix3fv", (void*)&w_glUniformMatrix3fv},
		{"glUniformMatrix4fv", (void*)&w_glUniformMatrix4fv},
		{"glDrawArrays", (void*)&w_glDrawArrays},
		{"glDrawElements", (void*)&w_glDrawElements},
		{"glDrawRangeElements", (void*)&w_glDrawRangeElements},
		{"glDrawElementsInstanced", (void*)&w_glDrawElementsInstanced},
		{"glDrawElementsBaseVertexOES", (void*)&w_glDrawElementsBaseVertexOES},
		{"glFenceSync", (void*)&w_glFenceSync},
		{"glClientWaitSync", (void*)&w_glClientWaitSync},
		{"glDeleteSync", (void*)&w_glDeleteSync},
		{"glFrontFace", (void*)&w_glFrontFace},
		{"glDetachShader", (void*)&w_glDetachShader},
		{"glUniform3f", (void*)&w_glUniform3f},
		{"glVertexAttrib1f", (void*)&w_glVertexAttrib1f},
		{"glGetShaderPrecisionFormat", (void*)&w_glGetShaderPrecisionFormat},
		{"glTexImage2D", (void*)&w_glTexImage2D},
		{"glTexStorage3D", (void*)&w_glTexStorage3D},
		{"glTexSubImage3D", (void*)&w_glTexSubImage3D},
		{"glFramebufferTextureLayer", (void*)&w_glFramebufferTextureLayer},
		{"glVertexAttribIPointer", (void*)&w_glVertexAttribIPointer},
		{"glUniform2i", (void*)&w_glUniform2i},
		{"glUniform4i", (void*)&w_glUniform4i},
		{"glStencilFunc", (void*)&w_glStencilFunc},
		{"glStencilOp", (void*)&w_glStencilOp},
		{"glStencilMask", (void*)&w_glStencilMask},
		{"glClearStencil", (void*)&w_glClearStencil},
		{"glWaitSync", (void*)&w_glWaitSync},
		{"glFlush", (void*)&w_glFlush},
		{"glDrawBuffer", (void*)&w_glDrawBuffer},
	};
	for( const E& X : Table ) if( !strcmp(X.N, Name) ) return X.F;
	return nullptr;
}

extern "C" void glesvk_LockedSwapBuffers(void) { Enter E; glesvk_SwapBuffers(); }
extern "C" void glesvk_LockedSetWindowSize(int W, int H) { Enter E; glesvk_SetWindowSize(W, H); }
