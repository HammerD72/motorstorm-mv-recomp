"""Copy verified selected PPU TUs and add observation scopes; retain raw bytes."""
import argparse,hashlib,json,re
from pathlib import Path

def sha(raw):return hashlib.sha256(raw).hexdigest()
def bind(sources,output,elf,manifest):
    policy=json.loads(Path(__file__).with_name('warp_pose_sites.json').read_text())
    if sha(elf.read_bytes())!=policy['elf_sha256']:raise ValueError('Unrecognized ELF')
    output=output.resolve()
    if any(output==p.resolve().parent or output in p.resolve().parents or p.resolve().parent in output.parents for p in sources):
        raise ValueError('Output overlaps input directory')
    seen=set();files=[];replacements={};copies={}
    for source in sources:
        raw=source.read_bytes();changed=raw;insertions=[]
        for address,site in policy['sites'].items():
            start=re.search(rb'^void func_'+address.encode()+rb'\(ppu_context\* ctx\) \{\r?\n',raw,re.M)
            if not start:continue
            if address in seen:raise ValueError('Duplicate binding')
            end=re.search(rb'^}\r?\n',raw[start.start():],re.M)
            if not end:raise ValueError('Missing body end')
            body=raw[start.start():start.start()+end.end()]
            # One hash per known lifter output; any other body fails closed.
            known=site['body_sha256'] if isinstance(site['body_sha256'],list) else [site['body_sha256']]
            if sha(body) not in known:raise ValueError('Reference body changed: '+address)
            seen.add(address)
            line=(f'        motorstorm::warp::Scope warp_pose_scope(ctx, motorstorm::warp::{site["site"]});\n').encode()
            insertions.append((start.end(),line))
        if not insertions:continue
        for pos,line in sorted(insertions,reverse=True):changed=changed[:pos]+line+changed[pos:]
        include=b'#include "diagnostics/warp_pose.h"\n'
        changed=include+changed;restored=changed[len(include):]
        for _,line in insertions:
            if restored.count(line)!=1:raise ValueError('Ambiguous inverse')
            restored=restored.replace(line,b'',1)
        if restored!=raw:raise ValueError('Inverse proof failed')
        dest=output/source.name
        if source.name in copies:raise ValueError('Duplicate output TU')
        copies[source.name]=changed
        files.append({'input':str(source.resolve()),'input_sha256':sha(raw),'output':str(dest),'output_sha256':sha(changed),'bytes':len(changed),'inverse_exact':True})
        replacements[str(source)]=str(dest)
    if seen!=set(policy['sites']):raise ValueError('Missing binding(s): '+str(set(policy['sites'])-seen))
    if output.exists():
        if set(p.name for p in output.iterdir())!=set(copies) or any((output/n).read_bytes()!=raw for n,raw in copies.items()):
            raise ValueError('Existing output differs; choose a fresh build directory')
    else:
        output.mkdir(parents=True)
        for name,raw in copies.items():(output/name).write_bytes(raw)
    result={'schema':1,'elf_sha256':policy['elf_sha256'],'sites':policy['sites'],'files':files,'replacements':replacements,'inverse_exact':True}
    manifest.write_text(json.dumps(result,indent=2)+'\n');return result

def main():
    p=argparse.ArgumentParser();p.add_argument('--source',action='append',type=Path,required=True)
    p.add_argument('--output',type=Path,required=True);p.add_argument('--elf',type=Path,required=True);p.add_argument('--manifest',type=Path,required=True)
    a=p.parse_args();r=bind(a.source,a.output,a.elf,a.manifest);print('Bound five pose sites in',len(r['files']),'fresh copied TUs; inverse exact')
if __name__=='__main__':main()
