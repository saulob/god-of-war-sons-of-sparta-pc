// What the static audit reads: the syntax trees of the scripts, the files of the repository and the includes of its sources.
// Compiled in memory by _process.ps1 (C# 5: Windows PowerShell 5.1 loads it too).
using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Management.Automation.Language;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

public sealed class SosScriptItem
{
    public string File, Old, Name;
    public int Line;
}

// A script parsed and walked once, with the nodes the audit asks for in the order of the script.
public sealed class SosScriptTree
{
    public string Path, Text, Problem = "";
    public ScriptBlockAst Ast;
    public int Nodes;
    public readonly List<AssignmentStatementAst> Assignments = new List<AssignmentStatementAst>();
    public readonly List<HashtableAst> Tables = new List<HashtableAst>();
    public readonly List<CommandAst> Commands = new List<CommandAst>();
    public readonly List<CommandAst> DotSources = new List<CommandAst>();
    public readonly List<ArrayLiteralAst> Lists = new List<ArrayLiteralAst>();
    public readonly List<FunctionDefinitionAst> Functions = new List<FunctionDefinitionAst>();
    public readonly List<InvokeMemberExpressionAst> Calls = new List<InvokeMemberExpressionAst>();
    public readonly List<StringConstantExpressionAst> Strings = new List<StringConstantExpressionAst>();
    Dictionary<string, string> variables;
    static int parsed;

    public static int Parsed { get { return parsed; } }

    public SosScriptTree(string path)
    {
        Interlocked.Increment(ref parsed);
        Path = path;
        Text = File.ReadAllText(path);
        Token[] tokens;
        ParseError[] errors;
        Ast = Parser.ParseInput(Text, path, out tokens, out errors);
        if (errors.Length > 0) Problem = errors[0].Message;
        Ast.FindAll(Take, true).GetEnumerator().MoveNext();
    }

    bool Take(Ast node)
    {
        Nodes++;
        if (node is AssignmentStatementAst) Assignments.Add((AssignmentStatementAst)node);
        else if (node is HashtableAst) Tables.Add((HashtableAst)node);
        else if (node is CommandAst)
        {
            Commands.Add((CommandAst)node);
            if (((CommandAst)node).InvocationOperator == TokenKind.Dot) DotSources.Add((CommandAst)node);
        }
        else if (node is ArrayLiteralAst) Lists.Add((ArrayLiteralAst)node);
        else if (node is FunctionDefinitionAst) Functions.Add((FunctionDefinitionAst)node);
        else if (node is InvokeMemberExpressionAst) Calls.Add((InvokeMemberExpressionAst)node);
        else if (node is StringConstantExpressionAst) Strings.Add((StringConstantExpressionAst)node);
        return false;
    }

    public static SosScriptTree[] ReadMany(string[] paths, int workers)
    {
        SosScriptTree[] trees = new SosScriptTree[paths.Length];
        Parallel.For(0, paths.Length, new ParallelOptions { MaxDegreeOfParallelism = Math.Max(1, workers) }, delegate(int index) { trees[index] = new SosScriptTree(paths[index]); });
        return trees;
    }

    // The text of a constant expression: a string, a + of constants, a parenthesis, a variable the script assigned a constant.
    static string Constant(Ast ast, Dictionary<string, string> known)
    {
        string text;
        if (ast is StringConstantExpressionAst) return ((StringConstantExpressionAst)ast).Value;
        ExpandableStringExpressionAst expandable = ast as ExpandableStringExpressionAst;
        if (expandable != null) return expandable.NestedExpressions.Count == 0 ? expandable.Value : null;
        if (ast is ParenExpressionAst) return Constant(((ParenExpressionAst)ast).Pipeline, known);
        if (ast is CommandExpressionAst) return Constant(((CommandExpressionAst)ast).Expression, known);
        PipelineAst pipeline = ast as PipelineAst;
        if (pipeline != null) return pipeline.PipelineElements.Count == 1 && pipeline.PipelineElements[0] is CommandExpressionAst ? Constant(pipeline.PipelineElements[0], known) : null;
        BinaryExpressionAst sum = ast as BinaryExpressionAst;
        if (sum != null && sum.Operator == TokenKind.Plus)
        {
            string left = Constant(sum.Left, known), right = Constant(sum.Right, known);
            return left == null || right == null ? null : left + right;
        }
        VariableExpressionAst variable = ast as VariableExpressionAst;
        return variable != null && known.TryGetValue(variable.VariablePath.UserPath, out text) ? text : null;
    }

    // Variables the script assigns one constant string to anywhere ($hostModule = 'src/host_module.c'); one with two is null.
    Dictionary<string, string> Variables()
    {
        if (variables != null) return variables;
        Dictionary<string, string> table = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (AssignmentStatementAst assignment in Assignments)
        {
            VariableExpressionAst left = assignment.Left as VariableExpressionAst;
            string text = left == null ? null : Constant(assignment.Right, table), before;
            if (text == null || text.Length >= 260) continue;
            string name = left.VariablePath.UserPath;
            table[name] = table.TryGetValue(name, out before) && !string.Equals(before, text, StringComparison.OrdinalIgnoreCase) ? null : text;
        }
        return variables = table;
    }

    static readonly Regex extension = new Regex(@"\.[A-Za-z]+$");

    // Every mutation of the script that names its file and the text it replaces.
    public SosScriptItem[] Anchors()
    {
        List<SosScriptItem> found = new List<SosScriptItem>();
        foreach (HashtableAst table in Tables)
        {
            Ast file = null, old = null;
            foreach (Tuple<ExpressionAst, StatementAst> pair in table.KeyValuePairs)
            {
                string key = Constant(pair.Item1, Variables());
                if (string.Equals(key, "File", StringComparison.OrdinalIgnoreCase)) file = pair.Item2;
                else if (string.Equals(key, "Old", StringComparison.OrdinalIgnoreCase)) old = pair.Item2;
            }
            string path = Constant(file, Variables()), text = Constant(old, Variables());
            if (string.IsNullOrWhiteSpace(text) || path == null || !extension.IsMatch(path)) continue;
            found.Add(new SosScriptItem { File = path, Old = text, Line = table.Extent.StartLineNumber });
        }
        return found.ToArray();
    }

    static readonly Regex repositoryFile = new Regex(@"^(src|launcher|gpu|tests|tools|scripts|android|docs)[\\/][A-Za-z0-9_./\\+-]+\.(c|cc|cpp|h|hpp|inc|py|ps1|sh|cmake|json|java|md|txt)$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    static readonly Regex expression = new Regex(@"[*?]|\\\.|\\\\");
    static readonly Regex rootVariable = new Regex(@"^(script:)?(root|repo|reporoot|repositoryroot)$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

    // Repository-relative files the script names for itself: Join-Path $root 'tests\x.cpp', and lists of such paths (the files a
    // workspace copies). Paths of other trees (the TRG launcher's own src\) and regular expressions are not repository files.
    public SosScriptItem[] NamedFiles()
    {
        List<SosScriptItem> found = new List<SosScriptItem>();
        foreach (CommandAst command in Commands)
        {
            if (command.CommandElements.Count < 3 || !string.Equals(command.CommandElements[0].Extent.Text, "Join-Path", StringComparison.OrdinalIgnoreCase)) continue;
            VariableExpressionAst folder = command.CommandElements[1] as VariableExpressionAst;
            if (folder == null || !rootVariable.IsMatch(folder.VariablePath.UserPath)) continue;
            AddNamed(found, Constant(command.CommandElements[2], Variables()), command.Extent.StartLineNumber);
        }
        foreach (ArrayLiteralAst list in Lists)
        {
            if (list.Elements.Count < 2) continue;
            List<string> values = new List<string>();
            foreach (ExpressionAst element in list.Elements)
            {
                string value = Constant(element, Variables());
                if (value == null || !repositoryFile.IsMatch(value)) break;
                values.Add(value);
            }
            if (values.Count != list.Elements.Count) continue;
            foreach (string value in values) AddNamed(found, value, list.Extent.StartLineNumber);
        }
        return found.ToArray();
    }

    static void AddNamed(List<SosScriptItem> found, string value, int line)
    {
        if (value != null && repositoryFile.IsMatch(value) && !expression.IsMatch(value)) found.Add(new SosScriptItem { File = value, Line = line });
    }

    static bool SameName(string left, string right) { return string.Equals(left, right, StringComparison.OrdinalIgnoreCase); }

    // The string values a variable can have at a use: the items of an enclosing foreach, or a constant list assigned to it.
    List<string> ValuesAt(Ast use, string name, int depth)
    {
        List<string> values = new List<string>();
        if (depth > 3) return values;
        for (Ast node = use.Parent; node != null; node = node.Parent)
        {
            ForEachStatementAst loop = node as ForEachStatementAst;
            if (loop == null || !SameName(loop.Variable.VariablePath.UserPath, name)) continue;
            AddStrings(values, loop.Condition);
            foreach (VariableExpressionAst source in loop.Condition.FindAll(delegate(Ast part) { return part is VariableExpressionAst; }, true))
                values.AddRange(ValuesAt(loop, source.VariablePath.UserPath, depth + 1));
        }
        foreach (AssignmentStatementAst assignment in Assignments)
            if (assignment.Left is VariableExpressionAst && SameName(((VariableExpressionAst)assignment.Left).VariablePath.UserPath, name)) AddStrings(values, assignment.Right);
        return values;
    }

    static void AddStrings(List<string> values, Ast from)
    {
        foreach (StringConstantExpressionAst text in from.FindAll(delegate(Ast part) { return part is StringConstantExpressionAst; }, true)) values.Add(text.Value);
    }

    static void AddScript(List<string> names, string path)
    {
        if (!path.EndsWith(".ps1", StringComparison.OrdinalIgnoreCase)) return;
        string name = path.Substring(path.Replace('\\', '/').LastIndexOf('/') + 1);
        if (!names.Exists(delegate(string known) { return SameName(known, name); })) names.Add(name);
    }

    // The script files the script dot-sources, by file name: literal names, and names built from a variable that holds constants.
    public string[] DotSourcedNames()
    {
        List<string> names = new List<string>();
        foreach (CommandAst dot in DotSources)
        {
            List<string> literal = new List<string>();
            AddStrings(literal, dot);
            foreach (string text in literal) AddScript(names, text);
            foreach (ExpandableStringExpressionAst text in dot.FindAll(delegate(Ast part) { return part is ExpandableStringExpressionAst; }, true))
            {
                List<string> candidates = new List<string> { text.Value };
                foreach (ExpressionAst nested in text.NestedExpressions)
                {
                    if (!(nested is VariableExpressionAst)) continue;
                    string name = ((VariableExpressionAst)nested).VariablePath.UserPath;
                    List<string> filled = new List<string>();
                    foreach (string candidate in candidates)
                        foreach (string value in ValuesAt(text, name, 0)) filled.Add(candidate.Replace("${" + name + "}", value).Replace("$" + name, value));
                    candidates = filled;
                }
                foreach (string candidate in candidates) if (candidate.IndexOf('$') < 0) AddScript(names, candidate);
            }
        }
        return names.ToArray();
    }

    static readonly Regex scriptBlock = new Regex(@"^\[(System\.Management\.Automation\.)?scriptblock\]$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    static readonly Regex searchedName = new Regex(@"\.Name\s+-eq\s+'([^']+)'");

    // The function names the script searches for in a syntax tree, when it also creates script blocks: only it can define them.
    public string[] SearchedFunctions()
    {
        List<string> names = new List<string>();
        if (!Calls.Exists(delegate(InvokeMemberExpressionAst call) { return call.Static && SameName(call.Member.Extent.Text, "Create") && scriptBlock.IsMatch(call.Expression.Extent.Text); })) return names.ToArray();
        foreach (InvokeMemberExpressionAst call in Calls)
        {
            if (!SameName(call.Member.Extent.Text, "Find") && !SameName(call.Member.Extent.Text, "FindAll")) continue;
            if (call.Arguments == null || call.Arguments.Count < 1 || !(call.Arguments[0] is ScriptBlockExpressionAst)) continue;
            string text = call.Arguments[0].Extent.Text;
            if (text.IndexOf("FunctionDefinitionAst", StringComparison.OrdinalIgnoreCase) < 0) continue;
            foreach (Match match in searchedName.Matches(text)) names.Add(match.Groups[1].Value);
        }
        return names.ToArray();
    }

    public bool Holds(string value) { return Strings.Exists(delegate(StringConstantExpressionAst text) { return SameName(text.Value, value); }); }

    // The commands called by a constant name that is not in known.
    public SosScriptItem[] CommandsOutside(HashSet<string> known)
    {
        List<SosScriptItem> found = new List<SosScriptItem>();
        foreach (CommandAst command in Commands)
        {
            string name = command.GetCommandName();
            if (!string.IsNullOrEmpty(name) && !known.Contains(name)) found.Add(new SosScriptItem { Name = name, Line = command.Extent.StartLineNumber });
        }
        return found.ToArray();
    }
}

// The files of the repository as slash paths, with an index by file name for the lookups by the end of a path.
public sealed class SosRepositoryFiles
{
    readonly string root;
    readonly HashSet<string> files = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
    readonly Dictionary<string, List<string>> byName = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
    static readonly Regex source = new Regex(@"\.(h|hpp|inc|c|cc|cpp)$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    static readonly Regex include = new Regex("^\\s*#\\s*include\\s+\"([^\"]+)\"", RegexOptions.Multiline | RegexOptions.CultureInvariant | RegexOptions.Compiled);
    static readonly Regex header = new Regex(@"\.(h|hpp|inc)$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    static readonly Regex thirdParty = new Regex("(^|/)third_party/", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

    public SosRepositoryFiles(string root, string[] paths)
    {
        this.root = Path.GetFullPath(root).TrimEnd('\\', '/');
        foreach (string path in paths) Add(path);
    }

    public int Count { get { return files.Count; } }

    static string Leaf(string path) { return path.Substring(path.LastIndexOf('/') + 1); }

    void Add(string path)
    {
        List<string> same;
        path = path.Replace('\\', '/');
        if (path.Length == 0 || !files.Add(path)) return;
        if (!byName.TryGetValue(Leaf(path), out same)) byName[Leaf(path)] = same = new List<string>();
        same.Add(path);
    }

    // The C and C++ files below a folder that git does not list.
    public void AddSources(string folder)
    {
        string full = Path.Combine(root, folder);
        if (!Directory.Exists(full)) return;
        foreach (string file in Directory.EnumerateFiles(full, "*", SearchOption.AllDirectories))
            if (source.IsMatch(file)) Add(file.Substring(root.Length + 1));
    }

    public string[] Find(string relative)
    {
        List<string> same;
        string normal = Regex.Replace(relative.Replace('\\', '/'), "/{2,}", "/").TrimStart('/');
        if (files.Contains(normal) || File.Exists(Path.Combine(root, normal))) return new[] { normal };
        if (!byName.TryGetValue(Leaf(normal), out same)) return new string[0];
        return same.FindAll(delegate(string path) { return path.EndsWith("/" + normal, StringComparison.OrdinalIgnoreCase); }).ToArray();
    }

    // a/b/../c.h -> a/c.h
    public static string Resolve(string path)
    {
        List<string> parts = new List<string>();
        foreach (string part in path.Replace('\\', '/').Split('/'))
        {
            if (part == "..") { if (parts.Count > 0) parts.RemoveAt(parts.Count - 1); }
            else if (part.Length > 0 && part != ".") parts.Add(part);
        }
        return string.Join("/", parts);
    }

    public string Read(string relative) { return File.ReadAllText(Path.Combine(root, relative)).Replace("\r\n", "\n"); }

    // Quoted includes of a C or C++ file that resolve nowhere: beside the includer, or under any folder of the tree. External
    // holds, per file, a pattern of the headers that are fetched for its build; seen, the files already followed.
    public string[] UnresolvedIncludes(string start, HashSet<string> seen, IDictionary external)
    {
        List<string> problems = new List<string>();
        Stack<string> pending = new Stack<string>();
        pending.Push(start);
        while (pending.Count > 0)
        {
            string current = pending.Pop();
            if (!seen.Add(current)) continue;
            string fetched = external[current] as string;
            string folder = current.Substring(0, Math.Max(0, current.LastIndexOf('/')));
            foreach (Match match in include.Matches(Read(current)))
            {
                string name = match.Groups[1].Value;
                if (fetched != null && Regex.IsMatch(name, fetched, RegexOptions.IgnoreCase)) continue;
                string beside = Resolve(folder + "/" + name);
                string[] resolved = files.Contains(beside) ? new[] { beside } : Find(name);
                if (resolved.Length == 0) problems.Add(current + ": #include \"" + name + "\" exists nowhere in the tree");
                else if (header.IsMatch(resolved[0]) && !thirdParty.IsMatch(resolved[0]) && !seen.Contains(resolved[0])) pending.Push(resolved[0]);
            }
        }
        return problems.ToArray();
    }
}
