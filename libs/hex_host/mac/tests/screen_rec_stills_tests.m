// Headless ASan+UBSan tests for stills kept while recording: synthetic frames, no screen capture.
#include <assert.h>
#import "../screen_rec_mac.m"

static CMSampleBufferRef make_frame(uint8_t blue, double pts) {
    CVPixelBufferRef pb = NULL;
    NSDictionary *attrs = @{ (id)kCVPixelBufferIOSurfacePropertiesKey: @{} };
    assert(CVPixelBufferCreate(NULL, 320, 200, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs, &pb) == kCVReturnSuccess);
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *p = CVPixelBufferGetBaseAddress(pb);
    size_t n = CVPixelBufferGetBytesPerRow(pb) * 200u;
    for (size_t i = 0; i < n; i += 4) { p[i] = blue; p[i + 1] = 20; p[i + 2] = 20; p[i + 3] = 255; }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    CMVideoFormatDescriptionRef fd = NULL;
    assert(CMVideoFormatDescriptionCreateForImageBuffer(NULL, pb, &fd) == noErr);
    CMSampleTimingInfo ti = { kCMTimeInvalid, CMTimeMakeWithSeconds(pts, 1000000000), kCMTimeInvalid };
    CMSampleBufferRef out = NULL;
    assert(CMSampleBufferCreateReadyWithImageBuffer(NULL, pb, fd, &ti, &out) == noErr);
    CFMutableDictionaryRef att = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(CMSampleBufferGetSampleAttachmentsArray(out, true), 0);
    CFDictionarySetValue(att, (__bridge CFStringRef)SCStreamFrameInfoStatus, (__bridge CFNumberRef)@(SCFrameStatusComplete));
    CFRelease(fd); CVPixelBufferRelease(pb);
    return out;
}

void hex_cam_pip_set_selection_rect(double x, double y, double w, double h) { (void)x; (void)y; (void)w; (void)h; }

@implementation HexScreenRecorder (StillsTests)
- (void)openWriterForTest {
    _writer = [[AVAssetWriter alloc] initWithURL:_tempURL fileType:AVFileTypeMPEG4 error:nil];
    _videoInput = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
        outputSettings:@{ AVVideoCodecKey: AVVideoCodecTypeH264, AVVideoWidthKey: @320, AVVideoHeightKey: @200 }];
    _videoInput.expectsMediaDataInRealTime = YES;
    [_writer addInput:_videoInput];
    atomic_store(&_accepting, true);
}
- (void)showForTest:(uint8_t)blue {
    CMSampleBufferRef f = make_frame(blue, hex_host_seconds());
    SCStream *none = nil;
    dispatch_sync(_outputQueue, ^{ [self stream:none didOutputSampleBuffer:f ofType:SCStreamOutputTypeScreen]; });
    CFRelease(f);
}
- (void)stallForTest { [_videoInput markAsFinished]; assert(!_videoInput.readyForMoreMediaData); }
- (void)settleForTest {
    dispatch_sync(_outputQueue, ^{});
    dispatch_sync(hex_rec_stills_queue(), ^{});
}
- (void)closeForTest { atomic_store(&_accepting, false); [_writer cancelWriting]; }
@end

static HexScreenRecorder *make_recorder(NSString *dir, BOOL stills) {
    HexScreenRecorder *r = [[HexScreenRecorder alloc] initWithMode:0 wid:0 x:0 y:0 w:0 h:0 fps:30 hevc:0 maxHeight:0 scale1x:0
        capSys:0 capMic:0 finalURL:[NSURL fileURLWithPath:[dir stringByAppendingPathComponent:@"f.mp4"]]
        tempURL:[NSURL fileURLWithPath:[dir stringByAppendingPathComponent:stills ? @"a.mp4" : @"b.mp4"]]];
    r->_startReqMs = hex_now_ms();
    if (stills) r->_stillsDir = dir;
    pthread_mutex_lock(&g_rec_mu); g_rec = r; hex_state_set_locked(HEX_REC_RECORDING); pthread_mutex_unlock(&g_rec_mu);
    [r openWriterForTest];
    usleep(20000);
    return r;
}
static NSArray<NSString *> *stills_in(NSString *dir) {
    NSArray *all = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil];
    return [[all filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"self ENDSWITH '.jpg'"]]
        sortedArrayUsingComparator:^(NSString *a, NSString *b) { return [@(a.longLongValue) compare:@(b.longLongValue)]; }];
}
static uint8_t blue_of(NSString *path) {
    CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], NULL);
    CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, NULL);
    assert(CGImageGetWidth(img) == 320 && CGImageGetHeight(img) == 200);
    uint8_t px[4] = {0};
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(px, 1, 1, 8, 4, cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGContextDrawImage(ctx, CGRectMake(0, 0, 1, 1), img);
    CGContextRelease(ctx); CGColorSpaceRelease(cs); CGImageRelease(img); CFRelease(src);
    return px[0];
}

int main(void) {
    @autoreleasepool {
        char tmpl[] = "/tmp/hex-stills.XXXXXX";
        NSString *dir = [NSString stringWithUTF8String:mkdtemp(tmpl)];
        assert(hex_mac_screen_rec_keep_still(1) == 0u);
        assert(hex_mac_screen_rec_set_stills_dir(NULL, 4) == 0u && hex_mac_screen_rec_set_stills_dir((const uint8_t *)"a\0b", 3) == 0u);
        assert(hex_mac_screen_rec_set_stills_dir((const uint8_t *)"/x", 2) == 1u && strcmp(g_stills_dir, "/x") == 0);
        assert(hex_mac_screen_rec_set_stills_dir(NULL, 0) == 1u && g_stills_dir[0] == 0);

        HexScreenRecorder *r = make_recorder(dir, YES);
        assert(hex_mac_screen_rec_keep_still(3) == 1u);
        [r settleForTest];
        assert(stills_in(dir).count == 0); // nothing was on screen yet
        [r showForTest:250];
        usleep(60000);
        // The screen has not changed since: the frame from 60 ms ago is still the one to keep.
        assert(hex_mac_screen_rec_keep_still(60) == 1u);
        [r settleForTest];
        [r showForTest:120];
        assert(hex_mac_screen_rec_keep_still(38093) == 1u);
        [r settleForTest];
        NSArray<NSString *> *got = stills_in(dir);
        assert(got.count == 2 && [got[0] isEqualToString:@"60.jpg"] && [got[1] isEqualToString:@"38093.jpg"]);
        assert(abs(blue_of([dir stringByAppendingPathComponent:got[0]]) - 250) < 8);
        assert(abs(blue_of([dir stringByAppendingPathComponent:got[1]]) - 120) < 8);
        // An encoder that takes no more frames must not freeze the still on an old screen.
        [r stallForTest];
        [r showForTest:60];
        assert(hex_mac_screen_rec_keep_still(40000) == 1u);
        [r settleForTest];
        assert(abs(blue_of([dir stringByAppendingPathComponent:@"40000.jpg"]) - 60) < 8);
        assert([r setUserPaused:YES] && hex_mac_screen_rec_keep_still(70) == 0u);
        [r closeForTest];

        HexScreenRecorder *plain = make_recorder(dir, NO);
        [plain showForTest:10];
        assert(hex_mac_screen_rec_keep_still(9) == 0u);
        [plain closeForTest];
        assert(stills_in(dir).count == 3);

        // A recording is not over while a still is on its way to the folder its caller may now delete.
        HexScreenRecorder *late = make_recorder(dir, YES);
        [late showForTest:90];
        dispatch_semaphore_t disk = dispatch_semaphore_create(0);
        dispatch_async(hex_rec_stills_queue(), ^{ dispatch_semaphore_wait(disk, DISPATCH_TIME_FOREVER); });
        assert(hex_mac_screen_rec_keep_still(50000) == 1u);
        dispatch_sync(hex_ctrl_queue(), ^{ [late completeOnCtrlWithState:HEX_REC_FAILED]; });
        assert(hex_mac_screen_rec_status() == HEX_REC_RECORDING && stills_in(dir).count == 3);
        dispatch_semaphore_signal(disk);
        for (int i = 0; i < 500 && hex_mac_screen_rec_status() != HEX_REC_FAILED; i++) usleep(10000);
        assert(hex_mac_screen_rec_status() == HEX_REC_FAILED && stills_in(dir).count == 4);
        assert(hex_mac_screen_rec_keep_still(50001) == 0u);
        pthread_mutex_lock(&g_rec_mu); hex_state_set_locked(HEX_REC_IDLE); pthread_mutex_unlock(&g_rec_mu);
        [[NSFileManager defaultManager] removeItemAtPath:dir error:nil];
        printf("ok: screen_rec_stills_tests (ASan + UBSan)\n");
    }
    return 0;
}
