// Fake TVs on 127.0.0.x. "SelfTest.exe" checks discovery and installing; with a folder it also draws the window there.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace AirTizen.Installer
{
    class FakeTv
    {
        public string Ip, Api, Reply = "app_id[Test123456.App] installing[9]\ninstalling[60]\ninstalling[100]\ninstall completed\nspend time for wascmd is [3]ms\n";
        public string Folder = "/home/owner/share/tmp/sdk_tools";
        public bool Sdb = true, Capability = true, HoldsOpen;
        public int DropFirst, StepDelay, SilentFirst;
        public byte[] Stored;
        public string Command = "";
        public bool Cleaned;

        public FakeTv Start()
        {
            if (Sdb) Serve(26101, Debug);
            if (Api != null) Serve(8001, Http);
            return this;
        }

        void Serve(int port, Action<NetworkStream> handler)
        {
            var listener = new TcpListener(IPAddress.Parse(Ip), port);
            listener.Start();
            var thread = new Thread(() =>
            {
                while (true)
                {
                    var client = listener.AcceptTcpClient();
                    ThreadPool.QueueUserWorkItem(_ => { using (client) try { handler(client.GetStream()); } catch (IOException) { } });
                }
            });
            thread.IsBackground = true;
            thread.Start();
        }

        void Http(NetworkStream s)
        {
            if (s.Read(new byte[4096], 0, 4096) == 0) return;
            if (SilentFirst-- > 0) return;
            var body = Encoding.UTF8.GetBytes(Api);
            var head = Encoding.ASCII.GetBytes("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + body.Length + "\r\n\r\n");
            s.Write(head.Concat(body).ToArray(), 0, head.Length + body.Length);
        }

        static byte[] Exactly(NetworkStream s, int n)
        {
            var b = new byte[n];
            for (int at = 0, r; at < n; at += r) if ((r = s.Read(b, at, n - at)) == 0) throw new IOException();
            return b;
        }

        static void Send(NetworkStream s, string cmd, uint a, uint b, byte[] data)
        {
            var c = BitConverter.ToUInt32(Encoding.ASCII.GetBytes(cmd), 0);
            var f = new byte[24 + data.Length];
            Buffer.BlockCopy(new[] { c, a, b, (uint)data.Length, (uint)data.Sum(x => (long)x), ~c }, 0, f, 0, 24);
            data.CopyTo(f, 24);
            s.Write(f, 0, f.Length);
        }

        void Debug(NetworkStream s)
        {
            var none = new byte[0];
            var sync = new List<byte>();
            var service = "";
            uint mine = 100;
            while (true)
            {
                var h = Exactly(s, 24);
                var cmd = Encoding.ASCII.GetString(h, 0, 4);
                uint a = BitConverter.ToUInt32(h, 4), sum = BitConverter.ToUInt32(h, 16);
                var data = Exactly(s, BitConverter.ToInt32(h, 12));
                if ((uint)data.Sum(x => (long)x) != sum) throw new InvalidDataException("checksum");
                if (cmd == "CNXN")
                {
                    if (DropFirst-- > 0) return;
                    Send(s, "CNXN", 0x01000000, 4096, Encoding.ASCII.GetBytes("device::Fake::0"));
                }
                if (cmd == "OPEN")
                {
                    service = Encoding.UTF8.GetString(data).TrimEnd('\0');
                    mine++;
                    if (service == "capability:" && !Capability) { Send(s, "CLSE", 0, a, none); continue; }
                    Send(s, "OKAY", mine, a, none);
                    if (service == "capability:")
                    {
                        var text = "secure_protocol:disabled\nsdk_toolpath:" + Folder + "\n";
                        Send(s, "WRTE", mine, a, BitConverter.GetBytes((ushort)text.Length).Concat(Encoding.ASCII.GetBytes(text)).ToArray());
                        Send(s, "CLSE", mine, a, none);
                    }
                    if (service.StartsWith("shell:0 vd_appinstall "))
                    {
                        Command = service;
                        foreach (var line in Reply.Split(new[] { '\n' }, StringSplitOptions.RemoveEmptyEntries))
                        {
                            Thread.Sleep(StepDelay);
                            Send(s, "WRTE", mine, a, Encoding.ASCII.GetBytes(line + "\n"));
                        }
                        if (!HoldsOpen) Send(s, "CLSE", mine, a, none);
                    }
                    if (service == "shell:0 rmfile") { Cleaned = true; Send(s, "CLSE", mine, a, none); }
                }
                if (cmd == "WRTE" && service == "sync:")
                {
                    Send(s, "OKAY", mine, a, none);
                    sync.AddRange(data);
                    if (sync.Count < 8 || Encoding.ASCII.GetString(sync.Skip(sync.Count - 8).Take(4).ToArray()) != "DONE") continue;
                    var all = sync.ToArray();
                    sync.Clear();
                    var n = BitConverter.ToInt32(all, 4);
                    var path = Encoding.UTF8.GetString(all, 8, n);
                    if (!path.StartsWith(Folder + "/"))
                    {
                        var why = "You cannot push files to this path";
                        Send(s, "WRTE", mine, a, Encoding.ASCII.GetBytes("FAIL").Concat(BitConverter.GetBytes(why.Length)).Concat(Encoding.ASCII.GetBytes(why)).ToArray());
                        continue;
                    }
                    var file = new MemoryStream();
                    for (int at = 8 + n; Encoding.ASCII.GetString(all, at, 4) == "DATA"; at += 8 + BitConverter.ToInt32(all, at + 4))
                        file.Write(all, at + 8, BitConverter.ToInt32(all, at + 4));
                    Stored = file.ToArray();
                    Send(s, "WRTE", mine, a, Encoding.ASCII.GetBytes("OKAY\0\0\0\0"));
                }
            }
        }
    }

    static class SelfTest
    {
        static int failures;

        static void Check(bool ok, string what)
        {
            Console.WriteLine((ok ? "ok   " : "FAIL ") + what);
            if (!ok) failures++;
        }

        static string Api(string id, string name, string model, string mode, string computer, string type = "Samsung SmartTV")
        {
            return "{\"device\":{\"id\":\"" + id + "\",\"name\":\"" + name + "\",\"modelName\":\"" + model + "\",\"developerMode\":\"" + mode +
                   "\",\"developerIP\":\"" + computer + "\",\"type\":\"" + type + "\"},\"version\":\"2.0.25\"}";
        }

        static byte[] Wgt(string id, int size)
        {
            var stream = new MemoryStream();
            using (var zip = new ZipArchive(stream, ZipArchiveMode.Create, true))
            {
                using (var w = new StreamWriter(zip.CreateEntry("config.xml").Open()))
                    w.Write("<widget xmlns='http://www.w3.org/ns/widgets' xmlns:tizen='http://tizen.org/ns/widgets' version='1.2.3'>" +
                            "<tizen:application id='" + id + "'/><name>Test</name></widget>");
                var noise = new byte[size];
                new Random(1).NextBytes(noise);
                using (var e = zip.CreateEntry("noise", CompressionLevel.NoCompression).Open()) e.Write(noise, 0, size);
            }
            return stream.ToArray();
        }

        static string Fails(Action action)
        {
            try { action(); return null; }
            catch (InstallError e) { return e.Message; }
        }

        /// <summary>Saves pictures of the window with the fake TVs in it. The window itself stays off the screen.</summary>
        static void Draw(string folder, Package package)
        {
            var ips = Enumerable.Range(20, 5).Select(i => "127.0.0." + i);
            var main = new MainWindow(() => ips);
            main.Window.WindowStartupLocation = WindowStartupLocation.Manual;
            main.Window.Left = -5000;
            main.Window.ShowInTaskbar = main.Window.ShowActivated = false;
            Action<string> save = name =>
            {
                var root = (FrameworkElement)main.Window.Content;
                var size = new Size(main.Window.ActualWidth, main.Window.ActualHeight);
                var picture = new DrawingVisual();
                using (var d = picture.RenderOpen())
                {
                    d.DrawRectangle(main.Window.Background, null, new Rect(size));
                    d.DrawRectangle(new VisualBrush(root) { Stretch = Stretch.None, AlignmentX = AlignmentX.Left, AlignmentY = AlignmentY.Top }, null,
                        new Rect(root.Margin.Left, root.Margin.Top, root.ActualWidth, root.ActualHeight));
                }
                var bitmap = new RenderTargetBitmap((int)(size.Width * 1.5), (int)(size.Height * 1.5), 144, 144, PixelFormats.Pbgra32);
                bitmap.Render(picture);
                var png = new PngBitmapEncoder();
                png.Frames.Add(BitmapFrame.Create(bitmap));
                using (var file = File.Create(Path.Combine(folder, name + ".png"))) png.Save(file);
            };
            main.Window.Loaded += async (s, e) =>
            {
                main.Use(() => package, "Version 3.1.0, from GitHub");
                await main.Search();
                await System.Threading.Tasks.Task.Delay(300);
                save("empty");
                ips = Enumerable.Range(11, 6).Select(i => "127.0.0." + i);
                await main.Search();
                await System.Threading.Tasks.Task.Delay(300);
                save("found");
                var card = main.Cards.Where(c => c.Tv.State == TvState.Ready).ToList();
                var installs = card.Select(c => c.Install(() => package)).ToList();
                await System.Threading.Tasks.Task.Delay(2500);
                main.Window.Height = 1100;
                await System.Threading.Tasks.Task.Delay(300);
                save("installing");
                await System.Threading.Tasks.Task.WhenAll(installs);
                await System.Threading.Tasks.Task.Delay(300);
                save("done");
                Check(card.Count(c => c.Mood == "Good") == 2 && card.Count(c => c.Mood == "Bad") == 1, "the window shows two installs and one failure");
                main.Cards.Clear();
                main.Cards.Add(new TvCard(new TvInfo { Ip = "192.168.1.40", Name = "Living Room TV", Model = "UE65MU6100", State = TvState.Ready }));
                main.Cards.Add(new TvCard(new TvInfo { Ip = "192.168.1.43", Name = "Bedroom TV", Model = "UE43RU7100", LocalIp = "192.168.1.20", State = TvState.DeveloperModeOff }));
                main.Headline();
                main.Window.Height = 620;
                await System.Threading.Tasks.Task.Delay(300);
                save("readme");
                var row = (StackPanel)((DockPanel)main.Window.FindName("Support")).Children[0];
                main.ShowCoin((Button)row.Children[1], true);
                await System.Threading.Tasks.Task.Delay(300);
                save("support");
                main.Window.Close();
            };
            new Application().Run(main.Window);
        }

        [STAThread]
        static int Main(string[] args)
        {
            var living = new FakeTv { Ip = "127.0.0.11", Api = Api("a", "[TV] Living room &amp; bar", "QE65Q80", "1", "127.0.0.1"), DropFirst = 2, SilentFirst = 2 }.Start();
            var old = new FakeTv { Ip = "127.0.0.12", Capability = false, Folder = "/opt/usr/apps/tmp", HoldsOpen = true }.Start();
            var refuses = new FakeTv { Ip = "127.0.0.13", Api = Api("c", "Kitchen", "UE43", "1", "127.000.000.001"), Reply = "installing[10]\napp_id[x] install failed[118012]\ncmd_ret:0\n" }.Start();
            new FakeTv { Ip = "127.0.0.14", Sdb = false, Api = Api("d", "Bedroom", "UE50RU7100", "0", "") }.Start();
            new FakeTv { Ip = "127.0.0.15", Api = Api("e", "Office", "UE32", "1", "10.9.8.7") }.Start();
            new FakeTv { Ip = "127.0.0.16", Sdb = false, Api = Api("f", "Garage", "UE40", "1", "127.0.0.1") }.Start();
            new FakeTv { Ip = "127.0.0.17", Sdb = false, Api = Api("g", "Soundbar", "HW", "", "", "Samsung Speaker") }.Start();
            new FakeTv { Ip = "127.0.0.18", Sdb = false, Api = "<html>router</html>" }.Start();

            var found = new List<TvInfo>();
            Net.Scan(Enumerable.Range(10, 40).Select(i => "127.0.0." + i), tv => { lock (found) found.Add(tv); }).Wait();
            var by = found.ToDictionary(t => t.Ip.Substring(8));
            Check(string.Join(" ", by.Keys.OrderBy(k => k)) == "11 12 13 14 15 16", "finds six TVs, not the soundbar or the router");
            Check(by["11"].Name == "Living room & bar" && by["11"].Model == "QE65Q80", "reads name and model");
            Check(by["11"].State == TvState.Ready && by["12"].State == TvState.Ready && by["13"].State == TvState.Ready, "ready TVs");
            Check(by["14"].State == TvState.DeveloperModeOff && by["15"].State == TvState.OtherComputer && by["16"].State == TvState.NeedsRestart, "TVs that need a step");

            var package = Package.Parse(Wgt("Test123456.App", 300000));
            Check(package.Name == "Test" && package.Version == "1.2.3", "reads the package");
            Check(Fails(() => Package.Parse(Wgt("Test123456.App;reboot", 10))) != null && Fails(() => Package.Parse(new byte[50])) != null, "refuses a bad id and a file that is no package");

            var last = 0;
            var both = new[] { "11", "12" }.Select(k => System.Threading.Tasks.Task.Run(() =>
                Installer.Install(by[k], package, (t, p) => { if (k == "11") last = p; }))).ToArray();
            System.Threading.Tasks.Task.WaitAll(both);
            Check(living.Stored.SequenceEqual(package.Data) && last == 100 && living.Cleaned, "installs after two dropped connections, every byte intact, cleans up");
            Check(living.Command == "shell:0 vd_appinstall Test123456.App /home/owner/share/tmp/sdk_tools/airtizen-install.wgt", "install command");
            Check(old.Stored.SequenceEqual(package.Data) && old.Command.EndsWith("/opt/usr/apps/tmp/airtizen-install.wgt"), "Tizen 2.4 folder, stream left open, two TVs at once");
            var message = Fails(() => Installer.Install(by["13"], package, (t, p) => { }));
            Check(message != null && message.Contains("different key"), "failure despite cmd_ret:0");
            Check(Installer.Problem("") != null && Installer.Problem("cmd_ret:0") != null, "silence is not success");
            Check(Fails(() => Installer.Install(by["16"], package, (t, p) => { })).Contains("127.0.0.1"), "closed port names this PC's address");
            Check(Net.Normal("192.168.000.016") == "192.168.0.16" && Net.Normal("300.1.1.1") == null && Net.Normal("tv") == null, "addresses");
            living.StepDelay = 900;
            if (args.Length > 0) Draw(args[0], package);
            Console.WriteLine(failures == 0 ? "all passed" : failures + " failed");
            return failures;
        }
    }
}
