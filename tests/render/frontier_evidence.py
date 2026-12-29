"""Index Frontier sign-off records. This checks references, never certifies a render."""
import argparse
import json
from pathlib import Path
import re
from urllib.parse import unquote


ROOT = Path(__file__).resolve().parents[2]
TASKS = ("A01 A02 A03 B01 B02 B03 B04 W01 W02 W03 W04 C01 C02 C03 R01 R02 R03 R04 "
         "G01 G02 G03 P01 P02 P03 F01 V01 V02 D01 D02 M01 M02 L01 L02 T01 T02 T03 "
         "S01 S02 S03 M03 F02 X01 X02 X03 X04").split()


def check(condition, message):
    if not condition:
        raise ValueError(message)


def expand(pattern):
    # The checklist uses nested brace alternatives, including file suffixes.
    start = pattern.find("{")
    if start==-1:
        check("}" not in pattern, "unbalanced path "+pattern)
        yield pattern
        return
    depth, token = 0, start+1
    choices=[]
    for i in range(start,len(pattern)):
        c=pattern[i]
        depth+=int(c=="{")-int(c=="}")
        if (depth==1 and c==",") or not depth:
            check(i>token, "empty alternative "+pattern)
            choices.append(pattern[token:i])
            if not depth:
                for alt in choices:
                    yield from expand(pattern[:start]+alt+pattern[i+1:])
                return
            token=i+1
    raise ValueError("unbalanced path "+pattern)


def entries(task, text, artifacts):
    result = set()
    for label in re.split("、|，", text):
        if label.startswith("out/frontier-goal/"):
            label = label[len("out/frontier-goal/"):]
        elif re.match(r"[0-9a-f]{7,40}-", label):
            label = task+"/"+label
        elif not re.match(r"[A-Z]\d\d/", label):
            continue  # A note after the last reference.
        for name in expand(label):
            check(name.partition("/")[0] in TASKS and ".." not in Path(name).parts,
                  "unexpected artifact path "+name)
            if artifacts is None:
                result.add(name)
                continue
            matches = list(artifacts.glob(name))
            check(matches, task+" missing "+name)
            for path in matches:
                check(any(path.iterdir()) if path.is_dir() else path.stat().st_size>0, "empty "+str(path))
                result.add(path.relative_to(artifacts).as_posix())
    check(result, task+" has no artifact references")
    return sorted(result)


def index(text, artifacts):
    records = {}
    for match in re.finditer(r"^- \[([ x])\] \*\*(\w+)\*\* [^\n]+\n((?:  - [^\n]+\n)*)", text, re.M):
        mark, key, lines = match.groups()
        check(key not in records, "duplicate "+key)
        item = dict(checked=mark=="x", records=[])
        for line in lines.splitlines():
            fields = line[4:].split("｜")
            check(len(fields)==5 and all(fields), key+" incomplete evidence")
            kind, version, method, summary, tail = fields
            check(kind in ("证据","复测","部分验证"), key+" unexpected evidence label "+kind)
            item["records"].append(dict(kind=kind,version=version,method=method,summary=summary,
                                        paths=entries(key,tail,artifacts)))
        check(item["checked"]==any(e["kind"]=="证据" for e in item["records"]),
              key+" check mark disagrees with acceptance evidence")
        records[key]=item
    documented = re.findall(r"^\s*- (?:证据|复测|部分验证)｜", text, re.M)
    check(sum(len(item["records"]) for item in records.values()) == len(documented),
          "evidence outside a task")
    check(list(records)==TASKS, "missing, extra or reordered tasks")
    pending = [k for k in TASKS if not records[k]["checked"]]
    count = len(TASKS)-len(pending)
    check(f"当前进度 **{count}/{len(TASKS)}**" in text, "wrong progress count")
    check(not records["F01"]["checked"] or not set(TASKS[:TASKS.index("F01")]).intersection(pending), "missing F01 inputs")
    check(not records["F02"]["checked"] or not set(TASKS[:TASKS.index("F02")]).intersection(pending), "missing F02 inputs")
    check(not records["X04"]["checked"] or not pending, "X04 still has dependencies")
    return dict(checked=count, pending=pending, local_artifacts_checked=artifacts is not None, tasks=records)


def links(docs):
    for doc in docs.glob("frontier*.md"):
        for link in re.findall(r"\[[^\]]*\]\(([^)]+)\)",doc.read_text(encoding="utf8")):
            if "://" in link:
                continue
            name, _, anchor = unquote(link).partition("#")
            target=docs/name if name else doc
            check(target.is_file(), doc.name+" missing "+link)
            if anchor and target.suffix==".md":
                headings=re.findall(r"^#+\s+(.+)$",target.read_text(encoding="utf8"),re.M)
                check(anchor in [re.sub(r"[^\w\s-]","",h.lower()).strip().replace(" ","-")
                                 for h in headings], doc.name+" missing heading "+link)


def negative_tests(text):
    checked, reopened = "- [x] **F01**", "- [ ] **F01**"
    toggle = (checked, reopened) if checked in text else (reopened, checked)
    for old,new in (("**A03** ","**A02** "), toggle,
                    ("# FrontierRenderer", "  - 部分验证｜旧记录\n# FrontierRenderer"),
                    ("当前进度 **","当前进度 **0"),("  - 证据｜","  - 部分验证｜"),
                    ("out/frontier-goal/A01/","out/frontier-goal/A01/../")):
        check(old in text,"missing negative fixture "+old)
        try:
            index(text.replace(old,new,1),None)
        except ValueError:
            continue
        raise ValueError("accepted mutation "+new)
    check(list(expand("a{b,c{d,e}}"))==["ab","acd","ace"], "nested alternatives")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts",type=Path,help="Also check each referenced local file or directory")
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    source=(ROOT/"docs/frontier-goal.md").read_text(encoding="utf8")
    data=index(source,args.artifacts)
    links(ROOT/"docs")
    negative_tests(source)
    if args.output:
        args.output.parent.mkdir(parents=True,exist_ok=True)
        args.output.write_text(json.dumps(data,ensure_ascii=False,indent=2)+"\n",encoding="utf8")
    print(data["checked"],"checked entries in the document, pending",*data["pending"])
    print(sum(len(row["paths"]) for task in data["tasks"].values() for row in task["records"]),
          "local artifacts" if args.artifacts else "path patterns")
