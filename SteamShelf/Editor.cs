using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

sealed class Editor : Form
{
    readonly DataGridView grid = new DataGridView();
    readonly JavaScriptSerializer json = new JavaScriptSerializer();
    readonly Dictionary<string,string[]> titles;
    readonly string path;
    readonly string original;

    public Editor(string file, string[][] games)
    {
        path = file;
        original = File.ReadAllText(file);
        titles = json.Deserialize<Dictionary<string,string[]>>(original);
        Text = "SteamShelf  ·  游戏库";
        Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        Font = new Font("Microsoft YaHei UI", 10);
        BackColor = Color.White;
        ForeColor = Color.FromArgb(22, 42, 69);
        StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(930, 630);
        MinimumSize = new Size(720, 450);
        AutoScaleMode = AutoScaleMode.Dpi;
        Padding = new Padding(22, 16, 22, 14);
        var top = new Panel { Dock = DockStyle.Top, Height = 58 };
        top.Controls.Add(new Label { Text = "中文名和分类", Font = new Font(Font.FontFamily, 16, FontStyle.Bold),
            AutoSize = true, Location = new Point(0, 4) });
        var search = new TextBox { Width = 246, Location = new Point(637, 9) };
        var label = new Label { Text = "搜索", AutoSize = true, Location = new Point(586, 12) };
        top.Width = ClientSize.Width - Padding.Horizontal;
        top.Controls.AddRange(new Control[] { label, search });
        search.Anchor = label.Anchor = AnchorStyles.Top | AnchorStyles.Right;

        grid.Dock = DockStyle.Fill;
        grid.AllowUserToAddRows = grid.AllowUserToDeleteRows = grid.AllowUserToResizeRows = false;
        grid.RowHeadersVisible = grid.MultiSelect = grid.EnableHeadersVisualStyles = false;
        grid.AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill;
        grid.BackgroundColor = Color.White;
        grid.BorderStyle = BorderStyle.None;
        grid.GridColor = Color.FromArgb(224, 232, 239);
        grid.CellBorderStyle = DataGridViewCellBorderStyle.SingleHorizontal;
        grid.ColumnHeadersBorderStyle = DataGridViewHeaderBorderStyle.None;
        grid.ColumnHeadersDefaultCellStyle.BackColor = Color.FromArgb(24, 48, 78);
        grid.ColumnHeadersDefaultCellStyle.ForeColor = Color.White;
        grid.ColumnHeadersHeight = 38;
        grid.RowTemplate.Height = 34;
        grid.DefaultCellStyle.SelectionBackColor = Color.FromArgb(204, 237, 251);
        grid.DefaultCellStyle.SelectionForeColor = ForeColor;
        grid.DefaultCellStyle.Padding = new Padding(5, 0, 3, 0);
        grid.AlternatingRowsDefaultCellStyle.BackColor = Color.FromArgb(245, 248, 251);
        grid.Columns.Add("store", "平台");
        grid.Columns.Add("original", "原名");
        grid.Columns.Add("title", "中文名");
        grid.Columns.Add("tag", "推荐分类");
        grid.Columns.Add("category", "指定分类");
        int[] widths = { 9, 30, 31, 15, 15 };
        for (int i = 0; i < widths.Length; i++)
        {
            grid.Columns[i].FillWeight = widths[i];
            grid.Columns[i].ReadOnly = i != 2 && i != 4;
        }
        foreach (var game in games)
        {
            string[] item;
            if (!titles.TryGetValue(game[0], out item)) item = new string[0];
            var row = grid.Rows[grid.Rows.Add(game[1], game[2], game[4],
                game[3], item.Length > 1 ? item[1] : "")];
            row.Cells[2].Tag = game[4];
            row.Cells[4].Tag = item.Length > 1 ? item[1] : "";
            row.Tag = game[0];
            row.Cells[2].Style.ForeColor = row.Cells[4].Style.ForeColor = Color.FromArgb(0, 98, 127);
        }
        var bottom = new Panel { Dock = DockStyle.Bottom, Height = 55, Width = top.Width };
        var note = new Label { AutoSize = true, Location = new Point(0, 21) };
        Action filter = () => {
            grid.EndEdit();
            grid.CurrentCell = null;
            int count = 0;
            foreach (DataGridViewRow row in grid.Rows)
            {
                bool show = false;
                foreach (DataGridViewCell cell in row.Cells)
                    if (Convert.ToString(cell.Value).IndexOf(search.Text.Trim(), StringComparison.OrdinalIgnoreCase) >= 0)
                        show = true;
                row.Visible = show;
                if (show) count++;
            }
            note.Text = count + " 款游戏    双击蓝色列编辑。指定分类留空时采用推荐分类。";
        };
        search.TextChanged += delegate { filter(); };
        filter();
        var save = new Button { Text = "保存并刷新", Size = new Size(124, 37), Location = new Point(bottom.Width - 125, 15),
            BackColor = Color.FromArgb(0, 104, 136), ForeColor = Color.White, FlatStyle = FlatStyle.Flat };
        save.Click += Save;
        bottom.Controls.AddRange(new Control[] { note, save });
        save.Anchor = AnchorStyles.Right | AnchorStyles.Top;
        Controls.AddRange(new Control[] { grid, top, bottom });
    }

    void Save(object sender, EventArgs args)
    {
        grid.EndEdit();
        try
        {
            if (File.ReadAllText(path) != original)
                throw new IOException("词表已在别处更改，请重新打开后编辑。");
            foreach (DataGridViewRow row in grid.Rows)
            {
                var id = (string)row.Tag;
                string title = Convert.ToString(row.Cells[2].Value).Trim();
                string category = Convert.ToString(row.Cells[4].Value).Trim();
                if (title == (string)row.Cells[2].Tag && category == (string)row.Cells[4].Tag) continue;
                if (title.Length == 0 && category.Length == 0) titles.Remove(id);
                else if (category.Length == 0) titles[id] = new[] {title};
                else titles[id] = new[] {title, category};
            }
            var lines = new List<string>();
            foreach (var item in titles) lines.Add("  " + json.Serialize(item.Key) + ": " + json.Serialize(item.Value));
            var temp = path + ".tmp";
            File.WriteAllText(temp, "{\n" + String.Join(",\n", lines) + "\n}\n", new UTF8Encoding(false));
            File.Replace(temp, path, path + ".bak");
            DialogResult = DialogResult.OK;
        }
        catch (Exception ex) { MessageBox.Show(this, ex.Message, "无法保存词表"); }
    }
}
