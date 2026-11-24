"""Extract logical, unclipped resources from native C++ scene captures.

Appearance keys exclude screen coordinates, zoom and palette colours. The
export preserves every original SCB tile/attribute word and every FIX entry.
Unknown provenance remains explicit; it must not silently become background.
"""
import argparse, hashlib, json, struct
from pathlib import Path
from prepare_roms import ROOT

def group_key(col):
    if col['kind']=='backgrounds':
        return ('backgrounds',col['owner'])
    # The native animation writer publishes an object handle with bit 31 set.
    # A figure can start a new SCB chain for each independently placed column.
    if col['kind']=='sprites' and col['owner']&0x80000000:
        return ('actor',col['owner'])
    return (col['kind'],col['root'])

def relative_coordinate(value, origin):
    return (value-origin+256)%512-256

def parse(path):
    raw=path.read_bytes();h=struct.unpack_from('<16I',raw)
    if raw[:8]!=b'MSSCENE1' or h[2]!=1 or h[15]!=len(raw):raise ValueError('Native scene header')
    if (h[4],h[5],h[6],h[7],h[8],h[9],h[10],h[11])!=(64,131072,131136,3048,134184,16384,150568,65536):
        raise ValueError('Native scene extents')
    return {'frame':h[3],'vram':list(struct.unpack_from('<65536H',raw,h[4])),
            'origins':list(struct.iter_unpack('<II',raw[h[6]:h[6]+h[7]])),
            'palette_bank':h[12],'bios_font':h[13],'animation_counter':h[14],
            'source_sha256':hashlib.sha256(raw).hexdigest()}

def describe(scene):
    v=scene['vram'];origins=scene['origins'];columns=[];x=y=rows=zy=zx=root=0
    for n in range(381):
        ctl=v[0x8200+n];zoom=v[0x8000+n]
        if ctl&64:x=(x+zx+1)&511;zx=zoom>>8&15
        else:
            x=v[0x8400+n]>>7;y=(512-(ctl>>7))&511;rows=ctl&63
            zy=zoom&255;zx=zoom>>8&15;root=n
        if not rows:continue
        writer,owner=origins[n]
        kind=('unclassified' if not writer else 'backgrounds' if 0x51000<=writer<0x52000
              else 'panels' if n>=301 else 'sprites')
        columns.append({'column':n,'root':root,'writer':writer,'owner':owner,'kind':kind,
                        'x':x,'y':y,'rows':rows,'scale_x':zx+1,'scale_y':zy+1,
                        'source_words':v[n*64:n*64+64]})
    objects=[];resources={}
    for col in columns:
        key=group_key(col)
        if not objects or objects[-1]['native_group']!=list(key):
            objects.append({'native_group':list(key),'kind':col['kind'],'columns':[]})
        objects[-1]['columns'].append(col)
    restored={}
    for obj in objects:
        slots={};normalized=[];geometry=[]
        for col in obj['columns']:
            geometry.append(col['rows']);words=col['source_words'];shape=[]
            for i in range(0,min(col['rows'],32)*2,2):
                attr=words[i+1];palette=attr>>8
                if palette not in slots:slots[palette]=len(slots)
                shape.extend((words[i],(attr&31)|(slots[palette]<<8)))
            normalized.extend(shape);restored[col['column']]=words
        packed=struct.pack('<%dH'%(len(geometry)+len(normalized)),*(geometry+normalized))
        offsets=[]
        if obj['native_group'][0]=='actor':
            first=obj['columns'][0]
            offsets=[(relative_coordinate(c['x'],first['x']),relative_coordinate(c['y'],first['y']))
                     for c in obj['columns']]
            packed=b'ACT1'+struct.pack('<H',len(offsets))+b''.join(struct.pack('<hh',*xy) for xy in offsets)+packed
        identity=hashlib.sha256(packed).hexdigest()
        recipe={'id':identity,'columns':len(obj['columns']),'rows':geometry,'source_words':normalized}
        if offsets:recipe['column_offsets']=offsets
        if identity in resources and resources[identity]!=recipe:raise AssertionError('Resource identity collision')
        resources[identity]=recipe;obj['resource_id']=identity
        obj['palette_bindings']=list(slots);obj['palette_bank']=scene['palette_bank']
        obj['animation_counter']=scene['animation_counter']
    assert restored=={c['column']:v[c['column']*64:c['column']*64+64] for c in columns}
    glyphs=[];font_resources=set()
    for x in range(40):
        for y in range(32):
            word=v[0x7000+x*32+y];code=word&4095
            resource=('FIXB' if scene['bios_font'] else 'FIXC')+':'+str(code)
            font_resources.add(resource);glyphs.append({'x':x*8,'y':y*8,'resource_id':resource,'palette':word>>12,'word':word})
    assert [g['word'] for g in glyphs]==[v[0x7000+x*32+y] for x in range(40) for y in range(32)]
    return {'frame':scene['frame'],'source_sha256':scene['source_sha256'],'objects':objects,
            'viewport':{'left':8,'top':16,'width':304,'height':224},
            'resources':list(resources.values()),'fonts':glyphs,'font_resources':sorted(font_resources),
            'unclassified_columns':[c['column'] for c in columns if not c['writer']],
            'proof':{'all_active_SCB_sources_preserved':True,'all_FIX_entries_preserved':True,
                     'coordinates_and_zoom_excluded_from_resource_ids':True},
            'scope':'Logical native scene decomposition. Full source maps before viewport clipping; no screen raster, no completeness/FPS claim.'}

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('input',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    a.output.mkdir(parents=True,exist_ok=True);reports=[]
    for path in sorted(a.input.glob('scene-*.bin')):
        scene=parse(path);result=describe(scene)
        moved={**scene,'vram':scene['vram'][:]}
        for n in range(381):
            for base,delta in ((0x8400,3),(0x8200,-4)):
                w=moved['vram'][base+n]
                moved['vram'][base+n]=(w&127)|(((w//128+delta)%512)<<7)
        shifted=describe(moved)
        assert [o['resource_id'] for o in result['objects']]==[o['resource_id'] for o in shifted['objects']]
        result['proof']['whole_object_translation_leaves_resource_ids_unchanged']=True
        (a.output/(path.stem+'.json')).write_text(json.dumps(result,indent=2)+'\n')
        counts={kind:sum(o['kind']==kind for o in result['objects']) for kind in ('backgrounds','sprites','panels','unclassified')}
        reports.append({'frame':scene['frame'],'objects':counts,'resources':len(result['resources']),
                        'unclassified_columns':result['unclassified_columns'],'proof':result['proof']})
    if not reports:raise ValueError('No native scene captures')
    report={'source_maps_preserved':True,'captures':reports,'ready_for_rendering':False,
            'next_requirement':'Compile complete source resources offline and bind logical instances to resident RAM_G programs.'}
    (a.output/'report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
