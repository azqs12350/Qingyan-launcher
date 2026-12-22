using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Threading;
using System.Windows.Forms;

internal static class Program
{
    private const string Stamp = "%%STAMP%%";
    private const string ResourceName = "QingYanPayload";
    private const string HomeFolder = "清砚便携";

    [STAThread]
    private static int Main(string[] args)
    {
        string home = Environment.GetEnvironmentVariable("QINGYAN_HOME");
        if (string.IsNullOrEmpty(home))
        {
            home = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                HomeFolder);
        }

        string exePath = Path.Combine(Path.Combine(home, "bin"), "QingYan.exe");
        string stampPath = Path.Combine(home, ".payload");

        bool needExtract = !File.Exists(exePath);
        if (!needExtract)
        {
            try
            {
                needExtract = File.ReadAllText(stampPath).Trim() != Stamp;
            }
            catch
            {
                needExtract = true;
            }
        }

        if (needExtract)
        {
            try
            {
                Extract(home);
                File.WriteAllText(stampPath, Stamp);
            }
            catch (Exception error)
            {
                MessageBox.Show(
                    "解压清砚运行文件失败：\r\n" + error.Message + "\r\n\r\n目标目录：" + home,
                    "清砚便携版",
                    MessageBoxButtons.OK,
                    MessageBoxIcon.Error);
                return 1;
            }
        }

        try
        {
            ProcessStartInfo start = new ProcessStartInfo(exePath);
            start.WorkingDirectory = Path.GetDirectoryName(exePath);
            start.UseShellExecute = false;
            if (args != null && args.Length > 0)
            {
                start.Arguments = JoinArguments(args);
            }
            Process.Start(start);
            return 0;
        }
        catch (Exception error)
        {
            MessageBox.Show(
                "启动清砚失败：\r\n" + error.Message,
                "清砚便携版",
                MessageBoxButtons.OK,
                MessageBoxIcon.Error);
            return 1;
        }
    }

    private static string JoinArguments(string[] args)
    {
        System.Text.StringBuilder builder = new System.Text.StringBuilder();
        for (int i = 0; i < args.Length; i++)
        {
            if (i > 0)
            {
                builder.Append(' ');
            }
            string value = args[i];
            if (value.IndexOf(' ') >= 0 || value.IndexOf('\t') >= 0)
            {
                builder.Append('"').Append(value).Append('"');
            }
            else
            {
                builder.Append(value);
            }
        }
        return builder.ToString();
    }

    private static void Extract(string home)
    {
        Directory.CreateDirectory(home);
        bool keepUserData = File.Exists(Path.Combine(Path.Combine(home, "data"), "settings.json"));

        using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(ResourceName))
        {
            if (stream == null)
            {
                throw new InvalidOperationException("安装包资源缺失");
            }

            using (ZipArchive archive = new ZipArchive(stream, ZipArchiveMode.Read))
            {
                foreach (ZipArchiveEntry entry in archive.Entries)
                {
                    string name = entry.FullName.Replace('\\', '/');
                    if (name.EndsWith("/"))
                    {
                        continue;
                    }

                    // 老版本已存在用户数据时保留 data 目录，只覆盖程序文件
                    if (keepUserData && name.StartsWith("data/", StringComparison.OrdinalIgnoreCase))
                    {
                        continue;
                    }

                    string target = Path.Combine(home, name.Replace('/', Path.DirectorySeparatorChar));
                    string folder = Path.GetDirectoryName(target);
                    if (!string.IsNullOrEmpty(folder))
                    {
                        Directory.CreateDirectory(folder);
                    }

                    entry.ExtractToFile(target, true);
                }
            }
        }
    }
}
