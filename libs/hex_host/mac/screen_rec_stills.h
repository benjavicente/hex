// Stills kept while recording, for screen_rec_mac.m. Reaching one frame of a finished recording means
// decoding everything since its last sync frame (about 60 full-size frames), so a caller that knows a
// moment matters asks for it now. Best effort: a missing still is decoded instead. Each still is
// `<id>.jpg`, under the id the caller asked with.
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#define HEX_REC_STILLS_MAX_PENDING 2
static char g_stills_dir[4096];

@interface HexScreenRecorder (Stills)
- (void)holdStillFrame:(CMSampleBufferRef)sbuf;
- (BOOL)keepStill:(uint64_t)stillId;
@end

// Applies to the next recording only.
uint64_t hex_mac_screen_rec_set_stills_dir(const uint8_t *dir, uint64_t len) {
    if (len > 0u && (!dir || len >= sizeof(g_stills_dir) || memchr(dir, 0, (size_t)len))) return 0u;
    pthread_mutex_lock(&g_rec_mu);
    if (len > 0u) memcpy(g_stills_dir, dir, (size_t)len);
    g_stills_dir[len] = '\0';
    pthread_mutex_unlock(&g_rec_mu);
    return 1u;
}
static dispatch_queue_t hex_rec_stills_queue(void) {
    static dispatch_queue_t q; static dispatch_once_t once;
    dispatch_once(&once, ^{
        q = dispatch_queue_create("com.bloodhex.screenrec.stills",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    });
    return q;
}
// Copies the pixels, so ScreenCaptureKit gets its surface back at once.
static CGImageRef hex_rec_copy_frame(CVPixelBufferRef pb) {
    if (!pb || CVPixelBufferGetPixelFormatType(pb) != kCVPixelFormatType_32BGRA) return NULL;
    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return NULL;
    CGImageRef img = NULL;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CFDataRef data = CFDataCreate(NULL, CVPixelBufferGetBaseAddress(pb),
        (CFIndex)(CVPixelBufferGetBytesPerRow(pb) * CVPixelBufferGetHeight(pb)));
    CGDataProviderRef dp = data ? CGDataProviderCreateWithCFData(data) : NULL;
    if (cs && dp) {
        img = CGImageCreate(CVPixelBufferGetWidth(pb), CVPixelBufferGetHeight(pb), 8, 32, CVPixelBufferGetBytesPerRow(pb),
            cs, (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little, dp, NULL, false, kCGRenderingIntentDefault);
    }
    if (dp) CGDataProviderRelease(dp);
    if (data) CFRelease(data);
    if (cs) CGColorSpaceRelease(cs);
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    return img;
}
static BOOL hex_rec_write_still(CGImageRef img, NSString *path) {
    NSMutableData *data = [NSMutableData data];
    CGImageDestinationRef dst = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data,
        (__bridge CFStringRef)UTTypeJPEG.identifier, 1, NULL);
    if (!dst) return NO;
    CGImageDestinationAddImage(dst, img, (__bridge CFDictionaryRef)@{ (id)kCGImageDestinationLossyCompressionQuality: @0.95 });
    BOOL ok = CGImageDestinationFinalize(dst);
    CFRelease(dst);
    const char *fs = path.fileSystemRepresentation;
    return ok && fs && hex_mac_write_file_atomic((const uint8_t *)fs, (uint64_t)strlen(fs),
        (const uint8_t *)data.bytes, (uint64_t)data.length, 64u * 1024u * 1024u, 1) != 0;
}

@implementation HexScreenRecorder (Stills)
// Output queue only, like every use of `_stillFrame`.
- (void)holdStillFrame:(CMSampleBufferRef)sbuf {
    if (!_stillsDir) return;
    CVPixelBufferRef pb = CMSampleBufferGetImageBuffer(sbuf);
    if (pb) _stillFrame = (__bridge id)pb;
}
- (BOOL)keepStill:(uint64_t)stillId {
    if (!_stillsDir) return NO;
    // Entered before the check: whoever ends the recording clears `_accepting`, then waits for the group.
    dispatch_group_t group = _stillsGroup;
    dispatch_group_enter(group);
    if (!atomic_load(&_accepting)) { dispatch_group_leave(group); return NO; }
    dispatch_group_async(group, _outputQueue, ^{
        @autoreleasepool {
            if (atomic_load(&self->_stillsPending) >= HEX_REC_STILLS_MAX_PENDING) return;
            CGImageRef img = hex_rec_copy_frame((__bridge CVPixelBufferRef)self->_stillFrame);
            if (!img) return;
            NSString *name = [NSString stringWithFormat:@"%llu.jpg", (unsigned long long)stillId];
            NSString *path = [self->_stillsDir stringByAppendingPathComponent:name];
            atomic_fetch_add(&self->_stillsPending, 1);
            dispatch_group_async(group, hex_rec_stills_queue(), ^{
                @autoreleasepool { (void)hex_rec_write_still(img, path); }
                CGImageRelease(img);
                atomic_fetch_sub(&self->_stillsPending, 1);
            });
        }
    });
    dispatch_group_leave(group);
    return YES;
}
@end

// Keeps the frame on screen now. Returns at once; 0 when this recording keeps no stills.
uint64_t hex_mac_screen_rec_keep_still(uint64_t still_id) {
    pthread_mutex_lock(&g_rec_mu);
    HexScreenRecorder *rec = g_state == HEX_REC_RECORDING ? g_rec : nil;
    pthread_mutex_unlock(&g_rec_mu);
    return rec && [rec keepStill:still_id] ? 1u : 0u;
}
