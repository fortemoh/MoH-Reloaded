"""Test the candidate prediction callbacks with the actual engine types and counted query implementations."""
from pathlib import Path
import tempfile,subprocess as sp
root=Path(__file__).resolve().parents[2]
s=(root/'code/cgame/cg_predict.c').read_text()
def extract(name):
 start=s.index(name)
 return s[start:s.index('\n}',start)+2]+'\n'
start=s.index('static struct {',s.index('// Adjacent movement steps'))
body=s[start:s.index('} cg_lastMove;',start)+len('} cg_lastMove;')]+'\n'
body+=extract('static void CG_PlayerTrace(')+extract('static int CG_MovePointContents(')
reset='cg_lastMove.traceValid = cg_lastMove.pointValid = qfalse;'
assert s.count(reset)==1
pred=extract('void CG_PredictPlayerState(')
assert pred.index(reset)<pred.index('for (cmdNum = current')<pred.index('Pmove(&cg_pmove);')
assert 'cg_pmove.trace         = CG_PlayerTrace;' in pred and 'cg_pmove.pointcontents = CG_MovePointContents;' in pred
header=r'''#include <stddef.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "q_shared.h"
static cvar_t info;
static cvar_t *cg_traceinfo=&info;
static int calls,points;
static void CG_Trace(trace_t *out,const vec3_t p,const vec3_t lo,const vec3_t hi,const vec3_t q,int skip,int mask,qboolean cylinder,qboolean clip,const char *description){
    assert(clip==qtrue && !strcmp(description,"PlayerTrace"));
    ++calls;
    trace_t r={0};
    r.entityNum=calls;
    r.fraction=.5f;
    r.plane.normal[0]=1;
    r.contents=mask;
    r.location=-1;
    r.startsolid=cylinder;
    r.endpos[0]=p[0]+137.0f;
    r.endpos[1]=q[1]-31.0f;
    r.endpos[2]=lo&&hi?lo[2]+hi[2]:0;
    *out=r;
}
static int CG_PointContents(const vec3_t p, int pass){return ++points;}
'''
main=r'''
typedef struct {vec3_t start,end,mins,maxs;int skip,mask;qboolean cylinder,deep;} query;
static trace_t submit(const query *q){
    trace_t answer;
    CG_PlayerTrace(&answer,q->start,q->mins,q->maxs,q->end,q->skip,q->mask,q->cylinder,q->deep);
    return answer;
}
int main(void) {
    query base={{0,-8,26},{0,-8,25.75},{-16,-16,0},{16,16,56},11,93,qtrue,qfalse};
    for(int i=0;i<17;i++){
        resetMove();
        const int old=calls;
        trace_t first=submit(&base),second=submit(&base);
        assert(calls==old+1 && !memcmp(&first,&second,sizeof(first)));
        query changed=base;
        float *v[4]={changed.start,changed.end,changed.mins,changed.maxs};
        if(i<12)v[i/3][i%3]=nextafterf(v[i/3][i%3],INFINITY);
        else if(i==12)changed.skip++;
        else if(i==13)changed.mask++;
        else if(i==14)changed.cylinder=qfalse;
        else if(i==15)changed.deep=qtrue;
        else changed.start[0]=-0.0f;
        trace_t third=submit(&changed);
        assert(calls==old+2 && third.entityNum==calls);
        trace_t same=submit(&changed);
        assert(calls==old+2 && !memcmp(&third,&same,sizeof(third)));
        submit(&base);
        assert(calls==old+3);
    }
    int old=calls;
    resetMove();
    trace_t t={0};
    VectorCopy(base.start,t.endpos);
    CG_PlayerTrace(&t,t.endpos,base.mins,base.maxs,base.end,base.skip,base.mask,base.cylinder,base.deep);
    trace_t hit=submit(&base);
    assert(calls==old+1 && !memcmp(&hit,&t,sizeof(t)));
    resetMove();
    submit(&base);
    assert(calls==old+2);
    info.integer=1;submit(&base);submit(&base);
    assert(calls==old+4);
    info.integer=0;submit(&base);submit(&base);
    assert(calls==old+5);
    CG_PlayerTrace(&t,base.start,NULL,NULL,base.end,0,0,0,0);
    CG_PlayerTrace(&t,base.start,NULL,NULL,base.end,0,0,0,0);
    assert(calls==old+7);
    vec3_t p={-8,81,0};
    assert(CG_MovePointContents(p,7)==1 && CG_MovePointContents(p,7)==1);
    assert(CG_MovePointContents(p,8)==2);
    for(int i=0;i<3;i++){
        p[i]=nextafterf(p[i],INFINITY);
        assert(CG_MovePointContents(p,8)==3+i && CG_MovePointContents(p,8)==3+i);
    }
    resetMove();
    assert(CG_MovePointContents(p,8)==6);
    puts("All trace and point key changes, output aliasing, invalidation, missing bounds and trace logging passed.");
}
'''
with tempfile.TemporaryDirectory() as d:
 src=Path(d)/'callback.c'
 src.write_text(header+body+'static void resetMove(void) { '+reset+' }\n'+main)
 for opts in [['-O3'],['-O1','-fsanitize=address,undefined','-fno-sanitize-recover=all']]:
  sp.run(['xcrun','clang','-std=gnu17','-I',str(root/'code/qcommon'),'-D_LINUX=1',*opts,str(src),'-o',d+'/test'],check=True)
  sp.run([d+'/test'],check=True)
