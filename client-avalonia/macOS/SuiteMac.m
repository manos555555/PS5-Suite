#import <AudioToolbox/AudioToolbox.h>
#import <GameController/GameController.h>
#include <stdatomic.h>

// PCM arrives on the streaming thread. The Audio Queue callback returns slots
// to that thread without taking a managed lock or retaining a managed buffer.
enum { slots = 8 };
typedef struct {
    AudioQueueRef queue;
    AudioQueueBufferRef buffers[slots];
    atomic_bool busy[slots];
    bool started;
} Player;

static void returned(void *context, AudioQueueRef queue, AudioQueueBufferRef buf)
{
    Player *p = context;
    for (int i = 0; i < slots; ++i)
        if (p->buffers[i] == buf) {
            atomic_store(&p->busy[i], false);
            return;
        }
}

void sm_close(Player *p)
{
    if (!p) return;
    if (p->queue) AudioQueueDispose(p->queue, true);
    free(p);
}

Player *sm_open(int rate, int channels)
{
    if (rate < 8000 || rate > 192000 || channels < 1 || channels > 8) return NULL;
    Player *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    const UInt32 frameBytes = 2 * channels;
    AudioStreamBasicDescription fmt = {
        .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
        .mBytesPerPacket = frameBytes, .mFramesPerPacket = 1, .mBytesPerFrame = frameBytes,
        .mChannelsPerFrame = channels, .mBitsPerChannel = 16
    };
    if (AudioQueueNewOutput(&fmt, returned, p, NULL, NULL, 0, &p->queue)) {
        free(p);
        return NULL;
    }
    for (int i = 0; i < slots; ++i) {
        atomic_init(&p->busy[i], false);
        if (AudioQueueAllocateBuffer(p->queue, frameBytes * rate / 8, &p->buffers[i])) {
            sm_close(p);
            return NULL;
        }
    }
    return p;
}

int sm_push(Player *p, const uint8_t *pcm, int length)
{
    if (!p || !pcm || length <= 0 || length > p->buffers[0]->mAudioDataBytesCapacity) return -1;
    for (int i = 0; i < slots; ++i) {
        if (atomic_exchange(&p->busy[i], true)) continue;
        AudioQueueBufferRef b = p->buffers[i];
        memcpy(b->mAudioData, pcm, length);
        b->mAudioDataByteSize = length;
        if (AudioQueueEnqueueBuffer(p->queue, b, 0, NULL)) {
            atomic_store(&p->busy[i], false);
            return -1;
        }
        if (!p->started) {
            if (AudioQueueStart(p->queue, NULL)) return -1;
            p->started = true;
        }
        return 1;
    }
    return 0;
}

typedef struct {
    uint32_t buttons;
    int16_t lx, ly, rx, ry;
    uint8_t l2, r2;
} MacPad;

int sm_read(MacPad *state)
{
    @autoreleasepool {
        GCExtendedGamepad *pad = nil;
        for (GCController *controller in GCController.controllers) {
            pad = controller.extendedGamepad;
            if (pad) break;
        }
        if (!pad) return 0;
        // Same bit order as ChiakiNative.BTN_*. L2 and R2 are also analog.
        uint32_t buttons = 0;
        GCControllerButtonInput *touch = nil;
        if ([pad isKindOfClass:GCDualSenseGamepad.class])
            touch = ((GCDualSenseGamepad *)pad).touchpadButton;
        else if ([pad isKindOfClass:GCDualShockGamepad.class])
            touch = ((GCDualShockGamepad *)pad).touchpadButton;
        GCControllerButtonInput *inputs[] = {
            pad.buttonA, pad.buttonB, pad.buttonX, pad.buttonY,
            pad.dpad.left, pad.dpad.right, pad.dpad.up, pad.dpad.down,
            pad.leftShoulder, pad.rightShoulder, pad.leftThumbstickButton,
            pad.rightThumbstickButton, pad.buttonMenu, pad.buttonOptions, touch, pad.buttonHome
        };
        for (int i = 0; i < 16; ++i) if (inputs[i].pressed) buttons |= 1u << i;
        *state = (MacPad){
            buttons, pad.leftThumbstick.xAxis.value * 32767, -pad.leftThumbstick.yAxis.value * 32767,
            pad.rightThumbstick.xAxis.value * 32767, -pad.rightThumbstick.yAxis.value * 32767,
            pad.leftTrigger.value * 255, pad.rightTrigger.value * 255
        };
        return 1;
    }
}

// Local mouse capture for the focused stream only. All entry points run on
// AppKit's main thread. Never monitor keys or events in other applications.
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

typedef struct {
    double dx, dy;
    uint32_t held, pressed;
} MouseSample;
static MouseSample mouse;
static id mouseMonitor, resignObserver;
static __weak NSWindow *streamWindow;
static BOOL previousMoves;

void sm_mouse_release(void)
{
    if (!mouseMonitor) return;
    [NSEvent removeMonitor:mouseMonitor];
    mouseMonitor = nil;
    [NSNotificationCenter.defaultCenter removeObserver:resignObserver];
    resignObserver = nil;
    streamWindow.acceptsMouseMovedEvents = previousMoves;
    streamWindow = nil;
    mouse = (MouseSample){0};
    CGAssociateMouseAndMouseCursorPosition(true);
    [NSCursor unhide];
}

static NSEvent *handleMouse(NSEvent *event)
{
    if (!streamWindow || !streamWindow.isKeyWindow || event.window != streamWindow)
        return event;
    switch (event.type) {
        case NSEventTypeMouseMoved:
        case NSEventTypeLeftMouseDragged:
        case NSEventTypeRightMouseDragged:
        case NSEventTypeOtherMouseDragged:
            mouse.dx += event.deltaX;
            mouse.dy += event.deltaY;
            break;
        case NSEventTypeLeftMouseDown:
        case NSEventTypeRightMouseDown:
        case NSEventTypeOtherMouseDown:
            if (event.buttonNumber < 0 || event.buttonNumber > 2) return event;
            mouse.held |= 1u << event.buttonNumber;
            mouse.pressed |= 1u << event.buttonNumber;
            break;
        case NSEventTypeLeftMouseUp:
        case NSEventTypeRightMouseUp:
        case NSEventTypeOtherMouseUp:
            if (event.buttonNumber < 0 || event.buttonNumber > 2) return event;
            mouse.held &= ~(1u << event.buttonNumber);
            break;
        default: return event;
    }
    return nil;
}

int sm_mouse_capture(void)
{
    NSWindow *window = NSApp.keyWindow;
    if (!window || !NSApp.active || mouseMonitor) return 0;
    NSEventMask mask = NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged |
        NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDragged |
        NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown | NSEventMaskOtherMouseDown |
        NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp | NSEventMaskOtherMouseUp;
    mouseMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
        handler:^NSEvent *(NSEvent *e) { return handleMouse(e); }];
    if (!mouseMonitor) return 0;
    if (CGAssociateMouseAndMouseCursorPosition(false) != kCGErrorSuccess) {
        [NSEvent removeMonitor:mouseMonitor];
        mouseMonitor = nil;
        return 0;
    }
    streamWindow = window;
    previousMoves = window.acceptsMouseMovedEvents;
    window.acceptsMouseMovedEvents = YES;
    resignObserver = [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidResignKeyNotification
        object:window queue:nil usingBlock:^(NSNotification *note) { sm_mouse_release(); }];
    [NSCursor hide];
    return 1;
}

int sm_mouse_poll(MouseSample *sample)
{
    if (!mouseMonitor) return 0;
    *sample = mouse;
    mouse.dx = mouse.dy = 0;
    mouse.pressed = 0;
    return 1;
}
