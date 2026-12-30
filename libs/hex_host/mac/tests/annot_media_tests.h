// Headless ASan+UBSan tests for async native-resolution annotation media batch export.
// Included by parity_host_tests.m; uses synthetic AVAssetWriter MP4 (no devices, no windows).
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>

static void write_quadrant_mp4(const char *path, size_t w, size_t h, int n_frames) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
        NSError *err = nil;
        AVAssetWriter *wr = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&err];
        assert(wr && !err);
        NSDictionary *vs = @{
            AVVideoCodecKey: AVVideoCodecTypeH264,
            AVVideoWidthKey: @(w),
            AVVideoHeightKey: @(h),
        };
        AVAssetWriterInput *inp = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:vs];
        inp.expectsMediaDataInRealTime = NO;
        NSDictionary *pbAttrs = @{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
            (id)kCVPixelBufferWidthKey: @(w),
            (id)kCVPixelBufferHeightKey: @(h),
        };
        AVAssetWriterInputPixelBufferAdaptor *ad =
            [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:inp sourcePixelBufferAttributes:pbAttrs];
        assert([wr canAddInput:inp]);
        [wr addInput:inp];
        assert([wr startWriting]);
        [wr startSessionAtSourceTime:kCMTimeZero];
        for (int f = 0; f < n_frames; f++) {
            while (!inp.readyForMoreMediaData) usleep(1000);
            CVPixelBufferRef pb = NULL;
            assert(CVPixelBufferPoolCreatePixelBuffer(NULL, ad.pixelBufferPool, &pb) == kCVReturnSuccess && pb);
            CVPixelBufferLockBaseAddress(pb, 0);
            uint8_t *base = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
            size_t stride = CVPixelBufferGetBytesPerRow(pb);
            // Top-left = red, top-right = green, bottom-left = blue, bottom-right = yellow (BGRA).
            for (size_t y = 0; y < h; y++) {
                uint8_t *row = base + y * stride;
                for (size_t x = 0; x < w; x++) {
                    BOOL right = x >= w / 2, bottom = y >= h / 2;
                    uint8_t r = (!right && !bottom) || (right && bottom) ? 230 : 10;
                    uint8_t g = (right && !bottom) || (right && bottom) ? 230 : 10;
                    uint8_t b = (!right && bottom) ? 230 : 10;
                    row[x * 4 + 0] = b; row[x * 4 + 1] = g; row[x * 4 + 2] = r; row[x * 4 + 3] = 255;
                }
            }
            CVPixelBufferUnlockBaseAddress(pb, 0);
            assert([ad appendPixelBuffer:pb withPresentationTime:CMTimeMake(f * 500, 1000)]);
            CVPixelBufferRelease(pb);
        }
        [inp markAsFinished];
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [wr finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(sem); }];
        assert(dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) == 0);
        assert(wr.status == AVAssetWriterStatusCompleted);
    }
}

static int64_t wait_batch(uint64_t tok, uint8_t *out, uint64_t cap) {
    for (int i = 0; i < 1000; i++) {
        int64_t rc = hex_mac_annot_batch_poll(tok, out, cap);
        if (rc != 0) return rc;
        usleep(5000);
    }
    return 0;
}

static void test_annot_media_batch_async(const char *dir) {
    @autoreleasepool {
        char mp4[512], f1[512], f2[512], f3[512], sym[512], sheet[512], miss[512];
        snprintf(mp4, sizeof mp4, "%s/quad.mp4", dir);
        snprintf(f1, sizeof f1, "%s/bf1.png", dir);
        snprintf(f2, sizeof f2, "%s/bf2.png", dir);
        snprintf(f3, sizeof f3, "%s/bf3.png", dir);
        snprintf(sym, sizeof sym, "%s/bf_sym.png", dir);
        snprintf(sheet, sizeof sheet, "%s/bsheet.png", dir);
        snprintf(miss, sizeof miss, "%s/nope.mp4", dir);
        assert(symlink(f1, sym) == 0);

        // 1280x720 source with max_edge=640:
        // - f1 crops top-left 0.5x0.5 -> 640x360 (proves crop-before-downscale! pre-downscale would give 320x180)
        // - f2 crops bottom-left 0.5x0.5 at the SAME seek_ms=0 (proves duplicate-time dedup & top-left origin)
        // - f3 is full frame at seek_ms=500 -> scaled down to 640x360
        write_quadrant_mp4(mp4, 1280, 720, 3);

        // Reject invalid inputs cleanly.
        assert(hex_mac_annot_batch_submit(NULL, 0, (const uint8_t *)"H\t1", 3, NULL, 0, NULL, 0) == 0);
        assert(hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4), (const uint8_t *)"F\0x", 3, NULL, 0, NULL, 0) == 0);
        assert(hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4), (const uint8_t *)"H\t640\t160\t90\t8\t40\n", 19, NULL, 0, NULL, 0) == 0);
        assert(hex_mac_annot_batch_poll(0, NULL, 0) == -1);
        assert(hex_mac_annot_batch_poll(999999, NULL, 0) == -1);
        assert(hex_mac_annot_batch_cancel(999999, 0) == 0);

        NSString *spec = [NSString stringWithFormat:
            @"H\t640\t160\t90\t8\t40\n"
            @"F\t1\t0\t0.0\t0.0\t0.5\t0.5\t%s\n"
            @"S\t0\t10\t1280\t720\tfreehand\t#FFFFFF\t4.0\t1000,1000,0,2000,1000,10\n"
            @"B\tm1\t0.2\t0.2\t0.3\t0.3\n"
            @"F\t2\t0\t0.0\t0.5\t0.5\t1.0\t%s\n"
            @"F\t3\t500\t0.0\t0.0\t1.0\t1.0\t%s\n"
            @"F\t4\t500\t0.0\t0.0\t1.0\t1.0\t%s\n",
            f1, f2, f3, sym];
        const char *sc = spec.UTF8String;
        uint64_t tok = hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4),
            (const uint8_t *)sc, strlen(sc), (const uint8_t *)sheet, strlen(sheet),
            (const uint8_t *)"Batch", 5);
        assert(tok != 0);

        // Small buffer returns -2 without consuming the slot.
        uint8_t tiny[2] = {0};
        int64_t rc = wait_batch(tok, tiny, sizeof tiny);
        assert(rc == -2);
        uint8_t out[16] = {0};
        rc = hex_mac_annot_batch_poll(tok, out, sizeof out);
        assert(rc == 5);
        // sheet_ok=1, f1=1, f2=1, f3=1, symlink f4=0 (refused by atomic writer).
        assert(out[0] == 1 && out[1] == 1 && out[2] == 1 && out[3] == 1 && out[4] == 0);
        // Consumed on second poll.
        assert(hex_mac_annot_batch_poll(tok, out, sizeof out) == -1);

        size_t w = 0, h = 0;
        uint8_t *p1 = load_rgba(f1, &w, &h);
        assert(w == 640 && h == 360);
        // Top-left quadrant is red (sample away from stroke/badge).
        const uint8_t *c1 = p1 + (280 * w + 500) * 4;
        assert(c1[0] > 180 && c1[1] < 60 && c1[2] < 60);
        free(p1);

        uint8_t *p2 = load_rgba(f2, &w, &h);
        assert(w == 640 && h == 360);
        // Bottom-left quadrant is blue (confirms top-left crop origin, not flipped).
        const uint8_t *c2 = p2 + (180 * w + 320) * 4;
        assert(c2[2] > 180 && c2[0] < 60 && c2[1] < 60);
        free(p2);

        uint8_t *p3 = load_rgba(f3, &w, &h);
        assert(w == 640 && h == 360);
        free(p3);

        // 3 kept frames -> 2x2 grid: w = 2*160 + 3*8 = 344, h = 40 + 2*90 + 3*8 = 244.
        uint8_t *ps = load_rgba(sheet, &w, &h);
        assert(w == 344 && h == 244);
        free(ps);

        // A kept still is drawn instead of the video's frame; one that cannot be read is decoded.
        NSString *kspec = [NSString stringWithFormat:
            @"H\t640\t160\t90\t8\t40\nF\t1\t0\t0.5\t0.5\t1.0\t1.0\t%s\nP\t%s\nF\t2\t0\t0.5\t0.5\t1.0\t1.0\t%s\nP\t%s/gone.jpg\n",
            f1, f2, f3, dir];
        uint64_t ktok = hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4),
            (const uint8_t *)kspec.UTF8String, strlen(kspec.UTF8String), (const uint8_t *)sheet, strlen(sheet), NULL, 0);
        assert(ktok != 0 && wait_batch(ktok, out, sizeof out) == 3 && out[0] == 1 && out[1] == 1 && out[2] == 1);
        uint8_t *k1 = load_rgba(f1, &w, &h);
        assert(w == 320 && h == 180 && k1[(90 * w + 160) * 4 + 2] > 180 && k1[(90 * w + 160) * 4] < 60); // blue, as f2 is
        free(k1);
        uint8_t *k2 = load_rgba(f3, &w, &h);
        assert(w == 640 && h == 360 && k2[(180 * w + 320) * 4] > 180 && k2[(180 * w + 320) * 4 + 1] > 180); // yellow, from the video
        free(k2);
        // Frames without a still and frames whose still is unreadable reach the decoder together.
        NSMutableString *many = [NSMutableString stringWithString:@"H\t64\t160\t90\t8\t40\n"];
        for (int i = 0; i < 200; i++) {
            [many appendFormat:@"F\t%d\t0\t0\t0\t1\t1\t%s/many-%d.png\n", i + 1, dir, i];
            if (i % 2) [many appendFormat:@"P\t%s/gone.jpg\n", dir];
        }
        uint64_t ntok = hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4),
            (const uint8_t *)many.UTF8String, strlen(many.UTF8String), NULL, 0, NULL, 0);
        uint8_t mout[201] = {0};
        assert(ntok != 0 && wait_batch(ntok, mout, sizeof mout) == 201);
        for (int i = 1; i <= 200; i++) assert(mout[i] == 1);
        // With every frame kept, the video is not needed at all.
        NSString *aspec = [NSString stringWithFormat:@"F\t1\t0\t0\t0\t1\t1\t%s\nP\t%s\n", f1, f2];
        uint64_t atok = hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss),
            (const uint8_t *)aspec.UTF8String, strlen(aspec.UTF8String), (const uint8_t *)sheet, strlen(sheet), NULL, 0);
        assert(atok != 0 && wait_batch(atok, out, sizeof out) == 2 && out[0] == 1 && out[1] == 1);

        // Drawn ahead, a frame waits next to its still and leaves its place alone; the batch then moves it there.
        unlink(f1); unlink(f3);
        NSString *row = @"H\t640\t160\t90\t8\t40\n%@F\t1\t0\t0\t0\t0.5\t0.5\t%s\nP\t%s\nB\t%s\t0.1\t0.1\t0.2\t0.2\n";
        NSString *wait = [NSString stringWithFormat:@"%s.png", f2], *note = [NSString stringWithFormat:@"%s.note", f2];
        NSString *ah = [NSString stringWithFormat:row, @"A\t1\n", f1, f2, "m1"];
        assert(hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss), (const uint8_t *)ah.UTF8String, strlen(ah.UTF8String), NULL, 0, NULL, 0) != 0);
        for (int i = 0; i < 2000 && access(note.UTF8String, F_OK) != 0; i++) usleep(5000);
        assert(access(note.UTF8String, F_OK) == 0 && access(wait.UTF8String, F_OK) == 0 && access(f1, F_OK) != 0);
        while (hex_mac_annot_batch_cancel(UINT64_MAX, 1)) {}
        struct stat before, after;
        assert(stat(wait.UTF8String, &before) == 0);
        // A frame whose badge changed since is drawn again; the same one is moved, not drawn.
        NSString *other = [NSString stringWithFormat:row, @"", f3, f2, "m2"], *same = [NSString stringWithFormat:row, @"", f1, f2, "m1"];
        uint64_t otok = hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss), (const uint8_t *)other.UTF8String, strlen(other.UTF8String), (const uint8_t *)sheet, strlen(sheet), NULL, 0);
        assert(otok != 0 && wait_batch(otok, out, sizeof out) == 2 && out[0] == 1 && out[1] == 1 && access(wait.UTF8String, F_OK) == 0);
        uint64_t stok = hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss), (const uint8_t *)same.UTF8String, strlen(same.UTF8String), (const uint8_t *)sheet, strlen(sheet), NULL, 0);
        assert(stok != 0 && wait_batch(stok, out, sizeof out) == 2 && out[0] == 1 && out[1] == 1 && access(wait.UTF8String, F_OK) != 0);
        assert(stat(f1, &after) == 0 && after.st_ino == before.st_ino);
        // A place the renderer refuses is refused for a waiting image too.
        unlink(note.UTF8String);
        assert(hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss), (const uint8_t *)ah.UTF8String, strlen(ah.UTF8String), NULL, 0, NULL, 0) != 0);
        for (int i = 0; i < 2000 && access(note.UTF8String, F_OK) != 0; i++) usleep(5000);
        assert(access(wait.UTF8String, F_OK) == 0);
        NSString *link = [NSString stringWithFormat:row, @"", sym, f2, "m1"];
        uint64_t ltok = hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss), (const uint8_t *)link.UTF8String, strlen(link.UTF8String), NULL, 0, NULL, 0);
        assert(ltok != 0 && wait_batch(ltok, out, sizeof out) == 2 && out[1] == 0 && access(wait.UTF8String, F_OK) == 0);
        unlink(wait.UTF8String);
        // The note is still there, but its image is gone: drawn as usual.
        unlink(f1);
        stok = hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss), (const uint8_t *)same.UTF8String, strlen(same.UTF8String), (const uint8_t *)sheet, strlen(sheet), NULL, 0);
        assert(stok != 0 && wait_batch(stok, out, sizeof out) == 2 && out[1] == 1 && access(f1, F_OK) == 0);

        // Missing video completes cleanly with all-zero ok flags and sheet_ok=0.
        NSString *mspec = [NSString stringWithFormat:@"F\t1\t0\t0\t0\t1\t1\t%s\n", f1];
        uint64_t mtok = hex_mac_annot_batch_submit((const uint8_t *)miss, strlen(miss),
            (const uint8_t *)mspec.UTF8String, strlen(mspec.UTF8String),
            (const uint8_t *)sheet, strlen(sheet), NULL, 0);
        assert(mtok != 0);
        assert(wait_batch(mtok, out, sizeof out) == 2 && out[0] == 0 && out[1] == 0);

        // Cancel modes: 0 (poll observes -1 after exit), 1 (wait + reclaim), 2 (detach + auto-reclaim).
        uint64_t c0 = hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4),
            (const uint8_t *)sc, strlen(sc), NULL, 0, NULL, 0);
        assert(c0 != 0 && hex_mac_annot_batch_cancel(c0, 0) == 1);
        assert(wait_batch(c0, out, sizeof out) == -1);

        uint64_t c1t = hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4),
            (const uint8_t *)sc, strlen(sc), NULL, 0, NULL, 0);
        assert(c1t != 0 && hex_mac_annot_batch_cancel(c1t, 1) == 1);
        assert(hex_mac_annot_batch_poll(c1t, out, sizeof out) == -1);

        uint64_t c2t = hex_mac_annot_batch_submit((const uint8_t *)mp4, strlen(mp4),
            (const uint8_t *)sc, strlen(sc), NULL, 0, NULL, 0);
        assert(c2t != 0 && hex_mac_annot_batch_cancel(c2t, 2) == 1);
        assert(wait_batch(c2t, out, sizeof out) == -1);
    }
}
