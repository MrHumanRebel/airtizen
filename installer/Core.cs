// Finds Samsung TVs and installs a .wgt over the TV's own debug port (SDB), without Tizen Studio.
// C# 5 on purpose: build.ps1 uses the compiler that ships with Windows.
using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Xml;
using System.Xml.Linq;

namespace AirTizen.Installer
{
    /// <summary>A problem described in words meant for the user.</summary>
    public class InstallError : Exception
    {
        public readonly string Log;
        public InstallError(string message, string log = "") : base(message) { Log = log; }
    }

    public enum TvState { Off, DeveloperModeOff, OtherComputer, NeedsRestart, Ready }

    /// <summary>What one look at an address told about the TV there.</summary>
    public class TvInfo
    {
        public string Ip, Id, Name, Model, LocalIp;
        public TvState State;
    }

    public class Package
    {
        public byte[] Data;
        public string Id, Name, Version;

        public static Package Parse(byte[] data)
        {
            try
            {
                using (var zip = new ZipArchive(new MemoryStream(data)))
                using (var stream = zip.GetEntry("config.xml").Open())
                using (var reader = XmlReader.Create(stream)) // refuses DTDs by default
                {
                    var root = XDocument.Load(reader).Root;
                    var app = root.Elements().First(e => e.Name.LocalName == "application");
                    var name = root.Elements().FirstOrDefault(e => e.Name.LocalName == "name");
                    var id = (string)app.Attribute("id");
                    // The id becomes part of a command line on the TV.
                    if (!Regex.IsMatch(id, @"\A[A-Za-z0-9]{10}\.[A-Za-z0-9_.-]{1,64}\z")) throw new FormatException();
                    return new Package { Data = data, Id = id, Name = name == null ? id : name.Value.Trim(), Version = (string)root.Attribute("version") };
                }
            }
            catch (Exception)
            {
                throw new InstallError("This file is not a Samsung TV app (.wgt).");
            }
        }
    }

    /// <summary>The newest published AirTizen, fetched when it is first needed.</summary>
    public class Release
    {
        const string Latest = "https://api.github.com/repos/MrHumanRebel/airtizen/releases/latest";
        const int MaxBytes = 64 * 1024 * 1024;
        public string Version;
        string url, sha256;
        Package package;

        public static Release Find()
        {
            try
            {
                var json = (IDictionary)Json(Encoding.UTF8.GetString(Net.Get(Latest, 15000, 4 * 1024 * 1024)));
                var asset = ((IEnumerable)json["assets"]).Cast<IDictionary>().First(a => (string)a["name"] == "AirTizen.wgt");
                return new Release { Version = ((string)json["tag_name"]).TrimStart('v'), url = (string)asset["browser_download_url"],
                                     sha256 = ((string)asset["digest"]).Replace("sha256:", "") };
            }
            catch (Exception)
            {
                throw new InstallError("AirTizen could not be found on GitHub. Check the internet connection, or choose a .wgt file.");
            }
        }

        public Package Download()
        {
            lock (this)
            {
                if (package != null) return package;
                byte[] data;
                try { data = Net.Get(url, 30000, MaxBytes); }
                catch (Exception) { throw new InstallError("The download from GitHub failed. Check the internet connection."); }
                using (var sha = SHA256.Create())
                    if (!BitConverter.ToString(sha.ComputeHash(data)).Replace("-", "").Equals(sha256, StringComparison.OrdinalIgnoreCase))
                        throw new InstallError("The downloaded file is damaged. Try again.");
                return package = Package.Parse(data);
            }
        }

        internal static object Json(string text) { return new JavaScriptSerializer().DeserializeObject(text); }
    }

    public static class Net
    {
        public const int SdbPort = 26101, ApiPort = 8001;

        public static byte[] Get(string url, int timeout, int limit)
        {
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12 | (SecurityProtocolType)12288; // 1.3 where Windows has it
            var request = (HttpWebRequest)WebRequest.Create(url);
            request.UserAgent = "AirTizen-Installer";
            request.Timeout = request.ReadWriteTimeout = timeout;
            if (url.StartsWith("http:")) request.Proxy = null; // the TV is on this network
            using (var response = request.GetResponse())
            using (var stream = response.GetResponseStream())
            {
                var body = new MemoryStream();
                var buffer = new byte[65536];
                for (int n; (n = stream.Read(buffer, 0, buffer.Length)) > 0; body.Write(buffer, 0, n))
                    if (body.Length > limit) throw new IOException("too large");
                return body.ToArray();
            }
        }

        static IEnumerable<string> Addresses(bool routed)
        {
            return NetworkInterface.GetAllNetworkInterfaces()
                .Where(n => n.OperationalStatus == OperationalStatus.Up)
                .Select(n => n.GetIPProperties())
                // Virtual switches (WSL, Hyper-V) have no gateway, and no TV.
                .Where(p => !routed || p.GatewayAddresses.Any(g => g.Address.AddressFamily == AddressFamily.InterNetwork))
                .SelectMany(p => p.UnicastAddresses)
                .Where(a => a.Address.AddressFamily == AddressFamily.InterNetwork)
                .Select(a => a.Address.ToString());
        }

        // shortcut: 254 addresses around each of this PC's own; a TV elsewhere in a larger network is added by its IP.
        public static List<string> Neighbours()
        {
            var own = Addresses(true).ToList();
            return own.Select(a => a.Substring(0, a.LastIndexOf('.') + 1)).Distinct()
                .SelectMany(prefix => Enumerable.Range(1, 254).Select(i => prefix + i)).Except(own).ToList();
        }

        /// <summary>"192.168.000.016" as typed on some TVs, too. Null when it is not an IPv4 address.</summary>
        public static string Normal(string ip)
        {
            var parts = (ip ?? "").Trim().Split('.');
            byte octet;
            return parts.Length == 4 && parts.All(p => byte.TryParse(p, out octet)) ? string.Join(".", parts.Select(p => byte.Parse(p).ToString())) : null;
        }

        static string RouteTo(string ip)
        {
            using (var socket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp))
            {
                socket.Connect(ip, ApiPort); // picks the route, sends nothing
                return ((IPEndPoint)socket.LocalEndPoint).Address.ToString();
            }
        }

        static async Task<bool> Open(string ip, int port)
        {
            using (var client = new TcpClient())
            {
                var connect = client.ConnectAsync(ip, port);
                var ignored = connect.ContinueWith(t => t.Exception, TaskContinuationOptions.OnlyOnFaulted);
                return await Task.WhenAny(connect, Task.Delay(2500)) == connect && connect.Status == TaskStatus.RanToCompletion;
            }
        }

        /// <summary>Null when there is no TV at the address.</summary>
        public static async Task<TvInfo> Look(string ip)
        {
            var sdb = Open(ip, SdbPort);
            var api = Open(ip, ApiPort);
            await Task.WhenAll(sdb, api);
            if (!sdb.Result && !api.Result) return null;
            return await Task.Run(() => Describe(ip, sdb.Result, api.Result));
        }

        static TvInfo Describe(string ip, bool sdb, bool api)
        {
            var tv = new TvInfo { Ip = ip, Id = ip, Name = "Samsung TV", Model = "", LocalIp = RouteTo(ip) };
            string mode = null, computer = null;
            for (int attempt = 1; ; attempt++) try
            {
                var json = (IDictionary)Release.Json(Encoding.UTF8.GetString(Get("http://" + ip + ":" + ApiPort + "/api/v2/", 5000, 1024 * 1024)));
                var device = (IDictionary)json["device"];
                Func<string, string> field = key => Convert.ToString(device[key]);
                if (!sdb && field("type").IndexOf("TV", StringComparison.Ordinal) < 0) return null; // a soundbar, a phone
                if (field("name") != "") tv.Name = WebUtility.HtmlDecode(field("name")).Replace("[TV]", "").Trim();
                if (field("id") != "") tv.Id = field("id");
                tv.Model = field("modelName");
                mode = field("developerMode");
                computer = Normal(field("developerIP"));
                break;
            }
            catch (WebException) // a TV that just woke up answers slowly
            {
                if (attempt < 3) continue;
                if (!sdb) return null;
                break;
            }
            catch (Exception)
            {
                if (!sdb) return null; // something else that listens on the same port
                break;
            }
            var known = computer != null && computer != "0.0.0.0";
            // A PC on both cable and Wi-Fi has two addresses; the TV accepts only the one typed in.
            var ours = known && (computer == tv.LocalIp || Addresses(false).Contains(computer));
            if (ours) tv.LocalIp = computer;
            tv.State = mode == "0" ? TvState.DeveloperModeOff
                : known && !ours ? TvState.OtherComputer
                : sdb ? TvState.Ready
                : mode == "1" ? TvState.NeedsRestart : TvState.DeveloperModeOff;
            return tv;
        }

        /// <summary>Looks at all addresses at once and reports each TV as soon as it answers.</summary>
        public static async Task Scan(IEnumerable<string> addresses, Action<TvInfo> found)
        {
            await Task.WhenAll(addresses.Select(async ip =>
            {
                TvInfo tv = null;
                try { tv = await Look(ip); }
                catch (Exception) { } // one odd device must not end the search
                if (tv != null) found(tv);
            }));
        }
    }

    /// <summary>One SDB connection (the ADB wire format), one stream at a time.</summary>
    public sealed class Sdb : IDisposable
    {
        const uint CNXN = 0x4E584E43, AUTH = 0x48545541, OPEN = 0x4E45504F, OKAY = 0x59414B4F, WRTE = 0x45545257, CLSE = 0x45534C43;
        const int MaxPayload = 1024 * 1024;
        readonly TcpClient client;
        readonly NetworkStream net;
        readonly int chunk;
        readonly Queue<byte[]> inbox = new Queue<byte[]>();
        uint local, remote, command, arg0, arg1;
        byte[] payload;
        bool closed = true;

        public Sdb(string ip, string localIp)
        {
            client = new TcpClient(new IPEndPoint(IPAddress.Parse(localIp), 0));
            try
            {
                if (!client.ConnectAsync(ip, Net.SdbPort).Wait(8000)) throw new IOException("connect timed out");
                client.NoDelay = true;
                net = client.GetStream();
                Timeout(10000);
                Send(CNXN, 0x01000000, 4096, Encoding.ASCII.GetBytes("host::\0"));
                Receive();
                if (command == AUTH) throw new InstallError("This TV asks for a pairing key, which this installer does not support.");
                if (command != CNXN) throw new IOException("unexpected answer");
                chunk = (int)Math.Max(256, Math.Min(4096, arg1));
            }
            catch { client.Close(); throw; }
        }

        public void Dispose() { client.Close(); }
        public void Timeout(int milliseconds) { net.ReadTimeout = net.WriteTimeout = milliseconds; }

        void Send(uint cmd, uint a, uint b, byte[] data)
        {
            var frame = new byte[24 + data.Length];
            var sum = (uint)data.Sum(x => (long)x);
            Buffer.BlockCopy(new[] { cmd, a, b, (uint)data.Length, sum, ~cmd }, 0, frame, 0, 24); // little-endian, as Windows is
            data.CopyTo(frame, 24);
            net.Write(frame, 0, frame.Length);
        }

        byte[] Exactly(int count)
        {
            var data = new byte[count];
            for (int at = 0, n; at < count; at += n)
                if ((n = net.Read(data, at, count - at)) == 0) throw new IOException("the TV closed the connection");
            return data;
        }

        void Receive()
        {
            var head = Exactly(24);
            command = BitConverter.ToUInt32(head, 0);
            arg0 = BitConverter.ToUInt32(head, 4);
            arg1 = BitConverter.ToUInt32(head, 8);
            var length = BitConverter.ToUInt32(head, 12);
            if (BitConverter.ToUInt32(head, 20) != ~command || length > MaxPayload) throw new IOException("damaged frame");
            payload = Exactly((int)length);
        }

        /// <summary>Takes one frame; true when it was the OKAY for this stream.</summary>
        bool Pump()
        {
            Receive();
            if (arg1 != local) return false; // left over from the previous stream
            if (command == OKAY) { remote = arg0; return true; }
            if (command == WRTE) { inbox.Enqueue(payload); Send(OKAY, local, arg0, new byte[0]); }
            if (command == CLSE) closed = true;
            return false;
        }

        /// <summary>False when the TV does not offer the service.</summary>
        public bool Start(string service)
        {
            local++;
            inbox.Clear();
            closed = false;
            Send(OPEN, local, 0, Encoding.UTF8.GetBytes(service + "\0"));
            while (!closed) if (Pump()) return true;
            return false;
        }

        public void Stop()
        {
            if (!closed) Send(CLSE, local, remote, new byte[0]);
            closed = true;
        }

        public bool Write(byte[] data)
        {
            for (int at = 0; at < data.Length; at += chunk)
            {
                Send(WRTE, local, remote, data.Skip(at).Take(chunk).ToArray());
                while (!Pump()) if (closed) return false;
            }
            return true;
        }

        /// <summary>Null at the end of the stream.</summary>
        public byte[] Read()
        {
            while (inbox.Count == 0 && !closed) Pump();
            return inbox.Count > 0 ? inbox.Dequeue() : null;
        }

        public byte[] ReadAll()
        {
            var all = new MemoryStream();
            for (byte[] part; (part = Read()) != null;) all.Write(part, 0, part.Length);
            return all.ToArray();
        }
    }

    public static class Installer
    {
        /// <summary>Puts the package on the TV. Progress runs from 0 to 100. Returns the TV's log.</summary>
        public static string Install(TvInfo tv, Package package, Action<string, int> progress)
        {
            var log = new StringBuilder(package.Id + " " + package.Version + "\n");
            try
            {
                progress("Connecting…", 0);
                using (var sdb = Connect(tv))
                {
                    var file = Push(sdb, package.Data, log, percent => progress("Copying to the TV…", percent / 2));
                    progress("Installing…", 50);
                    var output = Run(sdb, "0 vd_appinstall " + package.Id + " " + file, percent => progress("Installing…", 50 + percent / 2));
                    log.Append(output);
                    try // Samsung's own tool removes the copied file the same way
                    {
                        sdb.Timeout(5000);
                        if (sdb.Start("shell:0 rmfile")) sdb.ReadAll();
                    }
                    catch (Exception) { }
                    var problem = Problem(output);
                    if (problem != null) throw new InstallError(problem, log.ToString());
                    return log.ToString();
                }
            }
            catch (InstallError e)
            {
                throw e.Log != "" ? e : new InstallError(e.Message, log.ToString());
            }
            catch (Exception e)
            {
                throw new InstallError("The connection to the TV was lost. Keep the TV on, close Tizen Studio if it is running, and try again.",
                    log + "\n" + e.GetBaseException().Message);
            }
        }

        static Sdb Connect(TvInfo tv)
        {
            for (int attempt = 1; ; attempt++)
            {
                try { return new Sdb(tv.Ip, tv.LocalIp); }
                catch (InstallError) { throw; }
                catch (Exception e) // the TV often drops the first connection after another one closed
                {
                    if (attempt == 3)
                        throw new InstallError("The TV refused this computer. Check that Developer mode on the TV has the address " + tv.LocalIp +
                            ", restart the TV, and close Tizen Studio if it is running.", e.GetBaseException().Message);
                }
                System.Threading.Thread.Sleep(500);
            }
        }

        static string Push(Sdb sdb, byte[] data, StringBuilder log, Action<int> progress)
        {
            var folders = new List<string> { "/home/owner/share/tmp/sdk_tools", "/opt/usr/apps/tmp" }; // Tizen 3.0 and later, 2.4
            if (sdb.Start("capability:"))
            {
                var told = Regex.Match(Encoding.UTF8.GetString(sdb.ReadAll()), @"sdk_toolpath:(/[\w./-]+)");
                if (told.Success) folders.Insert(0, told.Groups[1].Value);
            }
            foreach (var folder in folders.Distinct())
            {
                var path = folder.TrimEnd('/') + "/airtizen-install.wgt";
                var answer = Send(sdb, data, path, progress);
                if (answer == null) return path;
                log.Append(path + ": " + answer + "\n");
            }
            throw new InstallError("The TV did not accept the file. Restart the TV and try again.");
        }

        /// <summary>Null when the TV stored the file, otherwise its answer.</summary>
        static string Send(Sdb sdb, byte[] data, string path, Action<int> progress)
        {
            if (!sdb.Start("sync:")) return "no file service";
            const int block = 64 * 1024;
            var name = Encoding.UTF8.GetBytes(path);
            var open = sdb.Write(Sync("SEND", name.Length, name));
            for (int at = 0; open && at < data.Length; at += block)
            {
                open = sdb.Write(Sync("DATA", Math.Min(block, data.Length - at), data.Skip(at).Take(block).ToArray()));
                progress((int)(100L * Math.Min(at + block, data.Length) / data.Length));
            }
            // DONE carries the file time where the others carry a length.
            if (open) sdb.Write(Sync("DONE", (int)(DateTime.UtcNow - new DateTime(1970, 1, 1)).TotalSeconds, new byte[0]));
            var answer = new byte[0];
            for (byte[] part; answer.Length < 8 && (part = sdb.Read()) != null;) answer = answer.Concat(part).ToArray();
            sdb.Stop();
            var text = Encoding.UTF8.GetString(answer);
            return text.StartsWith("OKAY") ? null : text.Length > 8 ? text.Substring(8) : "refused";
        }

        static byte[] Sync(string id, int number, byte[] data)
        {
            return Encoding.ASCII.GetBytes(id).Concat(BitConverter.GetBytes(number)).Concat(data).ToArray();
        }

        static string Run(Sdb sdb, string command, Action<int> progress)
        {
            if (!sdb.Start("shell:" + command)) return "";
            sdb.Timeout(180000); // old TVs are silent for a long time while they unpack
            var output = "";
            try
            {
                for (byte[] part; (part = sdb.Read()) != null;)
                {
                    output += Encoding.UTF8.GetString(part);
                    var steps = Regex.Matches(output, @"installing\[(\d{1,3})\]");
                    if (steps.Count > 0) progress(Math.Min(100, int.Parse(steps[steps.Count - 1].Groups[1].Value)));
                    // Some TVs leave the stream open after the result.
                    if (Regex.IsMatch(output, @"install completed|install failed\[.*\n|spend time")) sdb.Timeout(3000);
                }
            }
            catch (IOException)
            {
                if (!Regex.IsMatch(output, @"install completed|install failed\[|spend time")) throw;
            }
            sdb.Stop();
            return output;
        }

        /// <summary>Null when the TV confirmed the install. It ends with "cmd_ret:0" either way.</summary>
        public static string Problem(string output)
        {
            Func<string, bool> has = pattern => Regex.IsMatch(output, pattern, RegexOptions.IgnoreCase);
            if (has(@"failed\[116\]")) return "The TV has no room for the app. Delete an app on the TV and try again.";
            if (has(@"install failed|val\[fail\]"))
            {
                if (has("not valid yet|is expired")) return "The TV says the app's certificate is out of date. Check the date and time on the TV.";
                if (has(@"\[118012\]|different certificate|not match|\[118, -22\]|\[118022\]"))
                    return "The TV already has a copy signed with a different key. Delete the app in the TV's Apps settings, then install again.";
                if (has(@"\[118, -4\]|\[118, -19\]|\[118019\]")) return "This TV's software cannot run the app.";
                if (has("certificate")) return "This TV did not accept the app's certificate.";
                return "The TV rejected the app. This file is probably signed with a different key than the copy on the TV. Use the AirTizen from GitHub, or delete the copy on the TV first.";
            }
            return has(@"install completed|installing\[100\]") ? null : "The TV did not confirm the install. Look for the app on the TV, or try again.";
        }
    }
}
