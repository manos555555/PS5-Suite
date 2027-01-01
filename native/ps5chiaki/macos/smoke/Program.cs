using Avalonia.Input;
using PS5Suite;
using System.Reflection;
using System.Runtime.InteropServices;
using static PS5Suite.ChiakiNative;

var library = NativeLibrary.Load(Path.Combine(args[0], "libps5chiaki.dylib"));
NativeLibrary.SetDllImportResolver(typeof(ChiakiNative).Assembly, (name, _, _) =>
    name == ChiakiNative.Lib ? library : IntPtr.Zero);
var mac = NativeLibrary.Load(Path.Combine(args[0], "libSuiteMac.dylib"));
foreach (var name in new[] { "sm_open", "sm_push", "sm_close", "sm_read",
    "sm_mouse_capture", "sm_mouse_poll", "sm_mouse_release" })
    NativeLibrary.GetExport(mac, name);
var count = 0;
foreach (var method in typeof(ChiakiNative).GetMethods(BindingFlags.Static | BindingFlags.NonPublic))
{
    if (method.GetCustomAttribute<DllImportAttribute>() == null) continue;
    NativeLibrary.GetExport(library, method.Name);
    ++count;
}
Console.WriteLine($"Resolved {count} native functions.");
if (pc_init() != 0) throw new Exception("pc_init failed");
var config = new PcConfig
{
    Host = "127.0.0.1",
    RegistKey = new byte[16],
    Morning = new byte[16],
    AccountId = new byte[8],
    Width = 1280,
    Height = 720,
    MaxFps = 60,
    Bitrate = 10000
};
foreach (int disable in new[] { 0, 1 })
{
    config.DisableAv = disable;
    var session = pc_create(ref config);
    if (session == IntPtr.Zero) throw new Exception("pc_create failed");
    pc_free(session);
}
Console.WriteLine("Created and released AV and controller-only sessions offline.");
foreach (var (codec, file) in new[] { (0, "red.h264"), (1, "red.hevc") })
{
    var data = File.ReadAllBytes(Path.Combine(args[1], file));
    var dec = pc_dec_create(codec);
    if (dec == IntPtr.Zero) throw new Exception("Decoder initialization failed");
    var pixels = Marshal.AllocHGlobal(128 * 96 * 4);
    try
    {
        if (pc_dec_push(dec, data, data.Length) != 1) throw new Exception("Frame rejected");
        if (pc_dec_pull_bgra(dec, pixels, 128 * 4, 96, out int w, out int h) != 1 ||
            w != 128 || h != 96) throw new Exception("Missing or incorrectly sized frame");
        for (int p = 0; p < w * h * 4; p += 4)
            if (Marshal.ReadByte(pixels, p) > 10 || Marshal.ReadByte(pixels, p + 1) > 10 ||
                Marshal.ReadByte(pixels, p + 2) < 240 || Marshal.ReadByte(pixels, p + 3) != 255)
                throw new Exception("Expected opaque red BGRA frame");
        Console.WriteLine($"{file} decoded correctly ({w}x{h})");
    }
    finally
    {
        pc_dec_free(dec);
        Marshal.FreeHGlobal(pixels);
    }
}

static void Check(bool ok, string message)
{
    if (!ok) throw new Exception(message);
    Console.WriteLine("PASS " + message);
}
var cfg = new RemoteBindings();
var input = cfg.State([Key.W, Key.D, Key.F, Key.LeftShift], 3, 123, -456);
Check(input.Lx == 32767 && input.Ly == -32767 && input.Rx == 123 && input.Ry == -456 &&
    input.Buttons == (BTN_BOX | BTN_L2 | BTN_R2 | BTN_L3) && input.L2 == 255 && input.R2 == 255, "combined keys and mouse triggers");
Check(cfg.State([], 0, 0, 0) == PadState.Idle, "all inputs released");
Check(cfg.State([Key.W, Key.S], 0, 0, 0).Ly == 0, "opposite directions cancel");
Check(cfg.State([Key.P, Key.G], 4, 0, 0).Buttons == (BTN_PS | BTN_PAD_LEFT | BTN_R3), "PS, touchpad, middle click");
Check(cfg.Assign("moveUp", 0, (int)Key.F) == "□   Square" && cfg.Slots["square"][0] == (int)Key.W, "swap duplicate key");
cfg.Assign("cross", 1, RemoteBindings.LeftMouse);
Check(cfg.State([], 1, 0, 0).Buttons == BTN_CROSS && cfg.State([Key.Space], 0, 0, 0).R2 == 255, "swap mouse binding");
cfg.Assign("moveUp", 0, 0);
cfg.Sensitivity = 1.9;
cfg.InvertY = true;
var settingsPath = Path.Combine(Path.GetTempPath(), Path.GetRandomFileName());
try
{
    cfg.Save(settingsPath);
    var loaded = RemoteBindings.Load(settingsPath);
    Check(!loaded.Uses(Key.F) && loaded.InvertY && loaded.Sensitivity == 1.9 && loaded.Slots["cross"][1] == -1, "saved changes round trip");
    File.WriteAllText(settingsPath, "{");
    Check(RemoteBindings.Load(settingsPath).Uses(Key.F), "corrupt settings fall back to defaults");
}
finally { File.Delete(settingsPath); }
var mouse = new MouseLook();
var (x, y) = mouse.Sample(4, 3, 8, cfg);
Check(x > 0 && y < 0, "aim and inverted vertical movement");
for (int i = 0; i < 22; i++) (x, y) = mouse.Sample(0, 0, 8, cfg);
Check(x == 0 && y == 0, "mouse stick returns to neutral");
Check(new PadState(BTN_L1, 55, 0, 0, 0, 0, 0).Or(input).Buttons == (BTN_L1 | input.Buttons), "controller and keyboard combine");
