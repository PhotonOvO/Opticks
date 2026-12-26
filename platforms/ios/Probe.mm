#include "Probe.h"
#import <Metal/Metal.h>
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
