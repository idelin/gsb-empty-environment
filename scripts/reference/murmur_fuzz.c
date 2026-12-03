#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
static uint32_t rotl32(uint32_t x, int r){return (x<<r)|(x>>(32-r));}
static uint32_t murmur(const uint8_t*data,int len,uint32_t seed){
  const int nblocks=len/4; uint32_t h1=seed; const uint32_t c1=0xcc9e2d51u,c2=0x1b873593u;
  const uint32_t*blocks=(const uint32_t*)(data+nblocks*4);
  for(int i=-nblocks;i;i++){uint32_t k1=blocks[i];k1*=c1;k1=rotl32(k1,15);k1*=c2;h1^=k1;h1=rotl32(h1,13);h1=h1*5+0xe6546b64u;}
  const uint8_t*tail=data+nblocks*4; uint32_t k1=0;
  switch(len&3){case 3:k1^=(uint32_t)tail[2]<<16;case 2:k1^=(uint32_t)tail[1]<<8;case 1:k1^=(uint32_t)tail[0];k1*=c1;k1=rotl32(k1,15);k1*=c2;h1^=k1;}
  h1^=(uint32_t)len; h1^=h1>>16; h1*=0x85ebca6bu; h1^=h1>>13; h1*=0xc2b2ae35u; h1^=h1>>16; return h1;
}
static int rd(void*buf,size_t n){size_t got=0; while(got<n){size_t r=fread((char*)buf+got,1,n-got,stdin); if(r==0)return 0; got+=r;} return 1;}
int main(void){
  uint32_t seed; uint32_t len;
  while(rd(&seed,4) && rd(&len,4)){
    uint8_t*buf=malloc(len?len:1);
    if(len && !rd(buf,len)){free(buf);break;}
    uint32_t h=murmur(buf,(int)len,seed);
    fwrite(&h,4,1,stdout); fflush(stdout);
    free(buf);
  }
  return 0;
}
