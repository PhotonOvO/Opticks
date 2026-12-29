"""Headless-only interaction check on a temporary copy of a generated quality page."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from frontier_lab import require
from frontier_quality_suite import read

PROBE = """
<script>
for(const [key,entry] of Object.entries(report.views)){
 view.value=key;view.dispatchEvent(new Event('change'));
 if(!get('values').textContent.includes(entry.hybrid.display_mae.toFixed(6)))throw Error('stale metric');
 if(get('rows').rows.length!==Object.keys(entry.hybrid.regions).length)throw Error('region count');
 get('rows').rows[1].querySelector('button').click();
 if(zone.hidden||!zone.style.width)throw Error('region');
 split.value=37;split.dispatchEvent(new Event('input'));
 if(get('bar').style.left!=='37%')throw Error('slider');
 get('reset').click();if(!zone.hidden||split.value!=='50')throw Error('reset');
 get('error').click();
 if(!get('right').src.endsWith(key+'/hybrid-error.png'))throw Error('heatmap');
 if(!get('candidate').href.endsWith(key+'/hybrid.exr'))throw Error('hdr');
 get('error').click();
}
document.body.dataset.check='ok';
</script>
"""


def run(folder, chrome):
    folder=folder.resolve()
    page=(folder/"index.html").read_text()
    data=json.loads((folder/"metrics.json").read_text())
    require(json.loads(page.split("const report=",1)[1].split(", get=id",1)[0])==data,
            "stale report")
    for v in data["views"]:
        for mode in ("cycles","hybrid"):
            require(read(folder/v/(mode+".exr")).shape==(540,960,3),"invalid HDR")
            require((folder/v/(mode+".png")).is_file(),"missing display image")
        require((folder/v/"hybrid-error.png").is_file(),"missing error map")
    with tempfile.TemporaryDirectory(dir=folder.parent) as temp:
        probe=Path(temp)/"probe.html"
        probe.write_text(page.replace("<title>",f'<base href="{folder.as_uri()}/"><title>')
                         .replace("</html>",PROBE+"</html>"))
        result=subprocess.run([str(chrome),"--headless","--disable-gpu","--no-first-run",
            "--disable-background-networking","--disable-sync","--disable-extensions",
            "--user-data-dir="+temp+"/profile","--dump-dom",probe.as_uri()],
            capture_output=True,timeout=60,check=True)
        require(b'<body data-check="ok">' in result.stdout,"interaction test failed")
    print(len(data["views"]), "views passed")


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("folder",type=Path)
    cli.add_argument("chrome",type=Path)
    run(**vars(cli.parse_args()))
