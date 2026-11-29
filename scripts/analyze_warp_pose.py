"""Validate a private warp-pose capture; report observations, not a warp verdict."""
import argparse,json,math,statistics,struct
from collections import defaultdict
from pathlib import Path
ROW=struct.Struct('<6Q4I2Q4I16I')
FIELDS='begin_tick end_tick sequence span guest_thread guest_lr object related kind phase argument_bits guest_flip flags host_thread matrix_ea node'.split()
NAMES={1:'physics_step',2:'visual_update',3:'chassis_copy',4:'transform_read',5:'hierarchy_write'}
def analyze(directory):
    receipt=json.loads((directory/'warp-pose.json').read_text());raw=(directory/'warp-pose.bin').read_bytes()
    if receipt.get('schema')!='warp-pose-v1-le' or receipt.get('record_bytes')!=ROW.size:raise ValueError('Unknown schema')
    if len(raw)!=receipt['records']*ROW.size or receipt['records']>receipt['capacity'] or not receipt['writers_quiescent']:raise ValueError('Invalid export size/admission')
    freq=receipt['qpc_frequency']
    if freq<=0:raise ValueError('Invalid QPC frequency')
    spans=defaultdict(list);groups=defaultdict(list);latencies=[];failed=0;nonfinite=0;step_arguments=[]
    for i,values in enumerate(ROW.iter_unpack(raw)):
        row=dict(zip(FIELDS,values[:16]));words=values[16:];row['words']=words
        if row['sequence']!=i or row['kind'] not in NAMES or row['phase'] not in (0,1):raise ValueError('Invalid record identity')
        if not row['begin_tick'] or row['end_tick']<row['begin_tick']:raise ValueError('Invalid capture bracket')
        spans[row['span']].append(row);latencies.append((row['end_tick']-row['begin_tick'])*1e6/freq)
        failed+=bool(row['flags']&2)
        if not row['phase'] and row['kind'] in (1,2):
            value=struct.unpack('<d',struct.pack('<Q',row['argument_bits']))[0]
            step_arguments.append({'kind':NAMES[row['kind']],'object':row['object'],'qpc':row['begin_tick'],'seconds':value if math.isfinite(value) else None,'bits':f'{row["argument_bits"]:016x}'})
        if row['flags']&3:continue
        fs=struct.unpack('<16f',struct.pack('<16I',*words));nonfinite+=sum(not math.isfinite(x) for x in fs)
        chosen=(row['kind']==3) or (row['kind']==4 and row['phase']) or (row['kind']==5 and not row['phase'])
        if chosen:
            key=(row['kind'],row['phase'],row['object'],row['node'] if row['kind']==5 else row['related'])
            if all(math.isfinite(x) for x in fs[12:15]):groups[key].append((row['begin_tick'],row['span'],fs[12:15]))
    unmatched=[];copy_checks=[]
    for span,rows in spans.items():
        if len(rows)!=2 or {r['phase'] for r in rows}!={0,1}:
            unmatched.append({'span':span,'records':len(rows),'kind':NAMES[rows[0]['kind']]});continue
        a,b=sorted(rows,key=lambda r:r['phase'])
        if a['kind']!=b['kind'] or a['object']!=b['object'] or a['guest_thread']!=b['guest_thread']:raise ValueError('Span identity mismatch')
        if a['kind']==3 and not ((a['flags']|b['flags'])&3):
            # The guest copy forces translation.w; xyz/rotation words are copied.
            copy_checks.append({'span':span,'equal_first_15_words':a['words'][:15]==b['words'][:15]})
    trajectories=[]
    for key,poses in groups.items():
        poses.sort();reversals=0;maximum=0;last=None
        for j in range(1,len(poses)):
            delta=tuple(poses[j][2][k]-poses[j-1][2][k] for k in range(3));length=math.sqrt(sum(v*v for v in delta));maximum=max(maximum,length)
            if last is not None and sum(a*b for a,b in zip(delta,last))<0:reversals+=1
            last=delta
        trajectories.append({'kind':NAMES[key[0]],'phase':key[1],'object':key[2],'related_or_node':key[3],'samples':len(poses),'direction_reversals':reversals,'largest_guest_displacement':maximum,'poses':poses})
    latency=sorted(latencies)
    return {'receipt':receipt,'export_valid':True,'read_failures':failed,'nonfinite_matrix_words':nonfinite,'spans':len(spans),'unmatched_spans':unmatched,
            'chassis_copy_pairs':len(copy_checks),'chassis_copy_differences':[x for x in copy_checks if not x['equal_first_15_words']],
            'capture_bracket_us':{'median':statistics.median(latency) if latency else None,'p95':latency[min(len(latency)-1,int(len(latency)*.95))] if latency else None,'max':max(latency) if latency else None},
            'step_arguments':step_arguments,'trajectories':trajectories,
            'limits':['Reversals include legitimate braking, steering and collisions; they are candidates only.','QPC brackets measure the inner record operation, not all observer overhead.','Guest flip is a handoff counter, not successful D3D12 Present or a simulation frame.','Matrix reads are bounded observations, not an atomic GPU/simulation snapshot.','Hierarchy events observe requested world transforms, not final GPU vertices.','No cross-object identity or clock drift is inferred without consumer evidence.']}
def main():
    p=argparse.ArgumentParser();p.add_argument('directory',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    result=analyze(a.directory);a.output.write_text(json.dumps(result,indent=2,allow_nan=False)+'\n')
    print('Valid export:',result['spans'],'spans;',result['chassis_copy_pairs'],'copy pairs;',len(result['chassis_copy_differences']),'copy differences')
if __name__=='__main__':main()
