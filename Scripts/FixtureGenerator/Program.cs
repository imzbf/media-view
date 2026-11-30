using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.Json;
using ImageMagick;
using ImageMagick.Drawing;

// Development-only generator; normal builds and tests use the checked-in fixtures.
// FFmpeg needs lavfi, libopenh264 and AAC; a separate libx265 build may generate HEVC.
if (args.Length is < 2 or > 3)
    throw new ArgumentException("Usage: FixtureGenerator <repository-root> <ffmpeg.exe> [hevc-ffmpeg.exe]");
var root = Path.GetFullPath(args[0]);
var ffmpeg = Path.GetFullPath(args[1]);
var fixtureEncoder = args.Length > 2 ? Path.GetFullPath(args[2]) : ffmpeg;
if (!Directory.Exists(Path.Combine(root, "shared", "test-support", "Fixtures")))
    throw new DirectoryNotFoundException("The repository root must contain shared/test-support/Fixtures.");
foreach (var encoder in new[] { ffmpeg, fixtureEncoder }.Distinct())
    if (!File.Exists(encoder)) throw new FileNotFoundException("Provide an installed development FFmpeg executable.", encoder);
var output = Path.Combine(root, "shared", "test-support", "Fixtures", "generated");
Directory.CreateDirectory(output);
using var image = new MagickImage(MagickColors.Black, 160, 96);
// The asymmetric chart makes rotations and mirror errors visible after decoding.
new Drawables().FillColor(MagickColors.Crimson).Rectangle(0, 0, 79, 47)
    .FillColor(MagickColors.LimeGreen).Rectangle(80, 0, 159, 47)
    .FillColor(MagickColors.RoyalBlue).Rectangle(0, 48, 79, 95)
    .FillColor(MagickColors.Gold).Rectangle(80, 48, 159, 95)
    .FillColor(MagickColors.White).Circle(20, 20, 28, 20).Draw(image);
image.SetProfile(ColorProfiles.SRGB);
image.Write(Path.Combine(output, "quadrants.png"));
image.Write(Path.Combine(output, "quadrants.jpg"));
image.Write(Path.Combine(output, "quadrants.tiff"));
image.Write(Path.Combine(output, "quadrants.webp"));
for (ushort orientation = 1; orientation <= 8; orientation++)
{
    using var oriented = image.Clone();
    var exif = new ExifProfile();
    exif.SetValue(ExifTag.Orientation, orientation);
    exif.SetValue(ExifTag.Make, "MediaView fixture");
    exif.SetValue(ExifTag.Model, "Synthetic quadrant chart");
    oriented.SetProfile(exif);
    oriented.Orientation = (Orientation)orientation;
    oriented.Write(Path.Combine(output, $"orientation-{orientation}.jpg"));
}
using (var transparent = new MagickImage(MagickColors.Transparent, 80, 64))
{
    new Drawables().FillColor(new MagickColor("#ee773388")).Rectangle(8, 8, 63, 47).Draw(transparent);
    transparent.Write(Path.Combine(output, "transparent.png"));
}
using (var still16 = image.Clone()) { still16.Depth = 16; still16.Write(Path.Combine(output, "sixteen-bit.tiff")); }

Run("-f", "lavfi", "-i", "testsrc2=size=160x96:rate=12", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100", "-t", "2", "-c:v", "libopenh264", "-b:v", "160k", "-c:a", "aac", "-b:a", "32k", "-movflags", "+faststart", "h264-audio.mp4");
Run("-display_rotation:v:0", "90", "-i", Path.Combine(output,"h264-audio.mp4"), "-c", "copy", "rotated.mov");
Run("-f", "lavfi", "-i", "testsrc2=size=160x96:rate=12", "-t", "2", "-c:v", "libx265", "-b:v", "100k", "-tag:v", "hvc1", "hevc.mp4");
Run("-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100", "-t", "1", "-c:a", "aac", "audio-only.mp4");
File.WriteAllBytes(Path.Combine(output,"damaged.mp4"), [0,1,2,3,4,5]);
var videos = Directory.GetFiles(output, "*.mp4").Concat(Directory.GetFiles(output,"*.mov")).Select(Path.GetFileName).ToArray();
var manifest = new {
    generator = "Scripts/FixtureGenerator", fixtureEncoder = Path.GetFileName(fixtureEncoder) + " with libx265 (fixture creation only)", license = "CC0-1.0: synthetic test media generated for MediaView",
    images = new { sourceWidth=160, sourceHeight=96, exifOrientations=Enumerable.Range(1,8).Select(i=>new{file=$"orientation-{i}.jpg",orientation=i,width=i>=5?96:160,height=i>=5?160:96}) },
    videos,
    files = Directory.GetFiles(output).Where(p=>!p.EndsWith("manifest.json")).Order().Select(p=>new{name=Path.GetFileName(p),sha256=Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(p)))})
};
File.WriteAllText(Path.Combine(output,"manifest.json"), JsonSerializer.Serialize(manifest,new JsonSerializerOptions{WriteIndented=true})+"\n");
Console.WriteLine($"Generated {Directory.GetFiles(output).Length} fixtures in {output}");

void Run(params string[] arguments)
{
    var start = new ProcessStartInfo(arguments.Contains("libx265") ? fixtureEncoder : ffmpeg) { UseShellExecute=false, CreateNoWindow=true, RedirectStandardError=true, RedirectStandardOutput=true };
    foreach(var a in new[]{"-hide_banner","-loglevel","error","-nostdin","-y"}) start.ArgumentList.Add(a);
    foreach(var a in arguments[..^1]) start.ArgumentList.Add(a);
    start.ArgumentList.Add(Path.Combine(output,arguments[^1]));
    using var process = Process.Start(start) ?? throw new IOException("Unable to start FFmpeg");
    var errors = process.StandardError.ReadToEndAsync();
    var stdout = process.StandardOutput.ReadToEndAsync();
    process.WaitForExit();
    if(process.ExitCode!=0) throw new IOException(errors.GetAwaiter().GetResult());
}
