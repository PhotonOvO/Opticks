#include "Probe.h"
#import <Metal/Metal.h>
#ifdef HMOBILE_CINEMATIC
#import <MetalFX/MetalFX.h>
#endif
#import <UIKit/UIKit.h>
#import <QuartzCore/CAMetalLayer.h>
#include <mach/mach.h>
#include <stdexcept>

// A single retained UIKit layer, updated at 2 Hz outside the renderer.
@interface OpticksStatsLabel : UILabel
@property(nonatomic, copy) NSString* report;
@property(nonatomic) BOOL compact;
- (void)refresh;
- (void)toggleDetails;
@end

@implementation OpticksStatsLabel
- (void)toggleDetails
{
    self.compact = !self.compact;
    [self refresh];
}
- (void)drawTextInRect:(CGRect)rect
{
    [super drawTextInRect:CGRectInset(rect, 10, 7)];
}
- (void)refresh
{
    CGRect area = self.superview.safeAreaLayoutGuide.layoutFrame;
    if (CGRectIsEmpty(area)) area = self.superview.bounds;
    const CGFloat size = MIN(14, MIN(CGRectGetHeight(area)/29, CGRectGetWidth(area)/48));
    if (self.font.pointSize != size || !self.text.length)
        self.font = [UIFont monospacedSystemFontOfSize:size weight:UIFontWeightSemibold];
    self.text = self.compact ? [self.report componentsSeparatedByString:@"\n"].firstObject : self.report;
    const CGFloat width = ceil([@"0" sizeWithAttributes:@{NSFontAttributeName:self.font}].width *
                                (self.compact ? 33 : 40)) + 20;
    // Fixed-width rows fit the label. Avoid a second text layout just for sizing.
    NSUInteger rows = 1;
    for (const char* c = self.text.UTF8String; c && *c; ++c)
        rows += *c == '\n';
    const CGFloat height = self.compact ? 44 : ceil(rows * self.font.lineHeight)+18;
    self.frame = CGRectMake(CGRectGetMinX(area)+10, CGRectGetMinY(area)+10, width, height);
}
@end

namespace soak
{
void present(void* drawable, std::shared_ptr<Presentation> sample)
{
    id<MTLDrawable> target = (__bridge id<MTLDrawable>)drawable;
    [target addPresentedHandler:^(id<MTLDrawable> frame) {
        const double t = frame.presentedTime;
        sample->seconds.store(t > 0 ? t : -1.);
    }];
    [target presentAfterMinimumDuration:1.0 / 60.0];
}

// Bounded ring of shared thumbnails. The same command buffer renders the
// composition, samples it, and copies it to the drawable. The app reads
// only slots whose presentation handler has already run.
struct LumaSampler
{
    static constexpr unsigned slots = 16;
    id<MTLComputePipelineState> kernel;
    id<MTLResidencySet> residency;
    id<MTLBuffer> data;
    id<MTL4ArgumentTable> tables[slots];
    uint64_t tag[slots]{};

    void init(id<MTLDevice> device)
    {
        static const char source[] = R"metal(
#include <metal_stdlib>
using namespace metal;
kernel void meter(texture2d<float, access::sample> image [[texture(0)]],
                  device uchar* luma [[buffer(0)]], uint2 p [[thread_position_in_grid]])
{
    constexpr sampler s(coord::normalized, filter::linear, address::clamp_to_edge);
    float3 sum = 0.;
    for (int j = 0; j < 5; ++j)
        for (int i = 0; i < 5; ++i)
            sum += image.sample(s, (float2(p) + (float2(i,j)+.5)/5.)/float2(128,72), level(0)).rgb;
    luma[p.y*128+p.x] = uchar(round(clamp(dot(sum,float3(.2126,.7152,.0722)) * (255./25.),0.,255.)));
}
)metal";
        NSError* error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:[NSString stringWithUTF8String:source]
                                                     options:nil error:&error];
        if (library)
            kernel = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"meter"] error:&error];
        if (!kernel) throw std::runtime_error(error.localizedDescription.UTF8String ?: "Cannot create luma kernel");
        data = [device newBufferWithLength:slots*lumaBytes options:MTLResourceStorageModeShared];
        residency = [device newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:&error];
        if (!data || !residency) throw std::runtime_error("Cannot create luma storage");
        [residency addAllocation:data];
        [residency commit];
        auto desc = [MTL4ArgumentTableDescriptor new];
        desc.maxTextureBindCount = 1;
        desc.maxBufferBindCount = 1;
        for (unsigned i=0; i<slots; ++i)
        {
            tables[i] = [device newArgumentTableWithDescriptor:desc error:&error];
            if (!tables[i]) throw std::runtime_error("Cannot create luma argument table");
            [tables[i] setAddress:data.gpuAddress + i*lumaBytes atIndex:0];
        }
    }
};

static LumaSampler sampler;
void encodeLuma(void* buffer, void* texture, uint64_t serial)
{
    @autoreleasepool
    {
        id<MTL4CommandBuffer> cmd = (__bridge id<MTL4CommandBuffer>)buffer;
        id<MTLTexture> src = (__bridge id<MTLTexture>)texture;
        if (!sampler.kernel) sampler.init(src.device);
        const unsigned i = serial % sampler.slots;
        sampler.tag[i] = serial;
        [sampler.tables[i] setTexture:src.gpuResourceID atIndex:0];
        [cmd useResidencySet:sampler.residency];
        auto enc = [cmd computeCommandEncoder];
        [enc barrierAfterQueueStages:MTLStageAll beforeStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
        [enc setComputePipelineState:sampler.kernel];
        [enc setArgumentTable:sampler.tables[i]];
        [enc dispatchThreads:MTLSizeMake(128,72,1) threadsPerThreadgroup:MTLSizeMake(8,8,1)];
        [enc endEncoding];
    }
}

const uint8_t* readLuma(uint64_t serial)
{
    const unsigned i = serial % sampler.slots;
    if (!sampler.data || sampler.tag[i]!=serial) throw std::runtime_error("Luma sample unavailable");
    return static_cast<const uint8_t*>(sampler.data.contents) + i*lumaBytes;
}

void saveTextures(void* drawable, void* history, const char* name)
{
    @autoreleasepool {
        id<MTLTexture> final = ((__bridge id<CAMetalDrawable>)drawable).texture;
        id<MTLTexture> resolved = (__bridge id<MTLTexture>)history;
        if (!resolved || resolved.pixelFormat != MTLPixelFormatRGBA16Float ||
            final.pixelFormat != MTLPixelFormatBGRA8Unorm ||
            resolved.width != final.width || resolved.height != final.height)
            throw std::runtime_error("Unexpected MetalFX or presentation texture");
        id<MTLCommandQueue> queue = [final.device newCommandQueue];
        for (id<MTLTexture> src in @[resolved, final]) {
            const bool hdr = src == resolved;
            if (hdr && std::string(name).rfind("burst/", 0) == 0) continue;
            NSUInteger stride = src.width * (hdr ? 8 : 4);
            NSUInteger bytes = stride * src.height;
            id<MTLBuffer> dst = [src.device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
            [blit copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                sourceSize:MTLSizeMake(src.width,src.height,1) toBuffer:dst destinationOffset:0
                destinationBytesPerRow:stride destinationBytesPerImage:bytes];
            [blit endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            std::string path = documents() + "/lighting/" + name + (hdr ? ".rgba16f" : ".bgra");
            if (cmd.status != MTLCommandBufferStatusCompleted ||
                ![[NSData dataWithBytesNoCopy:dst.contents length:bytes freeWhenDone:NO]
                    writeToFile:[NSString stringWithUTF8String:path.c_str()] atomically:YES])
                throw std::runtime_error("Metal diagnostic readback failed");
        }
    }
}

void showStats(void* layer, const char* text)
{
    CAMetalLayer* target = (__bridge CAMetalLayer*)layer;
    if (![target.delegate isKindOfClass:UIView.class]) return;
    // SDL's Metal view resets drawableSize to native pixels in layoutSubviews.
    // Keep the overlay outside that view so resizing it cannot invalidate drawables.
    UIView* host = ((UIView*)target.delegate).window;
    if (!host) return;
    static __weak OpticksStatsLabel* stats;
    OpticksStatsLabel* label = stats;
    if (!label || label.superview != host)
    {
        label = [[OpticksStatsLabel alloc] initWithFrame:CGRectZero];
        label.userInteractionEnabled = YES;
        label.numberOfLines = 0;
        label.backgroundColor = [UIColor colorWithWhite:0.025 alpha:0.58];
        label.textColor = [UIColor colorWithRed:1 green:0.94 blue:0.2 alpha:1];
        label.shadowColor = [UIColor colorWithWhite:0 alpha:0.9];
        label.shadowOffset = CGSizeMake(0, 1);
        label.layer.cornerRadius = 7;
        label.clipsToBounds = YES;
        [label addGestureRecognizer:[[UITapGestureRecognizer alloc]
            initWithTarget:label action:@selector(toggleDetails)]];
        [host addSubview:label];
        stats = label;
    }
    label.report = [NSString stringWithUTF8String:text];
    [label refresh];
}

void fitDrawable(void* layer, int width, int height)
{
    CAMetalLayer* target = (__bridge CAMetalLayer*)layer;
#ifdef HMOBILE_CINEMATIC
    if (@available(iOS 26.0, *))
    {
        static dispatch_once_t once;
        if (target.device) dispatch_once(&once, ^{
            NSLog(@"MetalFX frame interpolation supported=%d Metal4=%d",
                  [MTLFXFrameInterpolatorDescriptor supportsDevice:target.device],
                  [MTLFXFrameInterpolatorDescriptor supportsMetal4FX:target.device]);
        });
    }
#endif
    // SDL restores the view's pixel dimensions during UIKit layout.
    if (target.contentsGravity != kCAGravityResizeAspect)
        target.contentsGravity = kCAGravityResizeAspect;
    const CGSize size = CGSizeMake(width, height);
    if (!CGSizeEqualToSize(target.drawableSize, size))
        target.drawableSize = size;
}

int thermal() { return int(NSProcessInfo.processInfo.thermalState); }

double metalAllocatedMB(void* layer)
{
    return double(((__bridge CAMetalLayer*)layer).device.currentAllocatedSize) / (1024 * 1024);
}

double footprintMB(double& peakMiB)
{
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count)
        != KERN_SUCCESS) return -1;
    peakMiB = count >= TASK_VM_INFO_REV3_COUNT ? double(info.ledger_phys_footprint_peak) / (1024 * 1024) : -1;
    return double(info.phys_footprint) / (1024 * 1024);
}

std::string documents()
{
    return [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES)
        firstObject].fileSystemRepresentation;
}

void keepAwake(bool enabled) { UIApplication.sharedApplication.idleTimerDisabled = enabled; }
}
