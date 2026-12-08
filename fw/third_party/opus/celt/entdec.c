/* Copyright (c) 2001-2011 Timothy B. Terriberry
   Copyright (c) 2008-2009 Xiph.Org Foundation */
/*
   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions
   are met:

   - Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

   - Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
   OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
   EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
   PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
   PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
   NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stddef.h>
#include "os_support.h"
#include "arch.h"
#include "entdec.h"
#include "mfrngcod.h"

/*A range decoder.
  This is an entropy decoder based upon \cite{Mar79}, which is itself a
   rediscovery of the FIFO arithmetic code introduced by \cite{Pas76}.
  It is very similar to arithmetic encoding, except that encoding is done with
   digits in any base, instead of with bits, and so it is faster when using
   larger bases (i.e.: a byte).
  The author claims an average waste of $\frac{1}{2}\log_b(2b)$ bits, where $b$
   is the base, longer than the theoretical optimum, but to my knowledge there
   is no published justification for this claim.
  This only seems true when using near-infinite precision arithmetic so that
   the process is carried out with no rounding errors.

  An excellent description of implementation details is available at
   http://www.arturocampos.com/ac_range.html
  A recent work \cite{MNW98} which proposes several changes to arithmetic
   encoding for efficiency actually re-discovers many of the principles
   behind range encoding, and presents a good theoretical analysis of them.

  End of stream is handled by writing out the smallest number of bits that
   ensures that the stream will be correctly decoded regardless of the value of
   any subsequent bits.
  ec_tell() can be used to determine how many bits were needed to decode
   all the symbols thus far; other data can be packed in the remaining bits of
   the input buffer.
  @PHDTHESIS{Pas76,
    author="Richard Clark Pasco",
    title="Source coding algorithms for fast data compression",
    school="Dept. of Electrical Engineering, Stanford University",
    address="Stanford, CA",
    month=May,
    year=1976
  }
  @INPROCEEDINGS{Mar79,
   author="Martin, G.N.N.",
   title="Range encoding: an algorithm for removing redundancy from a digitised
    message",
   booktitle="Video & Data Recording Conference",
   year=1979,
   address="Southampton",
   month=Jul
  }
  @ARTICLE{MNW98,
   author="Alistair Moffat and Radford Neal and Ian H. Witten",
   title="Arithmetic Coding Revisited",
   journal="{ACM} Transactions on Information Systems",
   year=1998,
   volume=16,
   number=3,
   pages="256--294",
   month=Jul,
   URL="http://www.stanford.edu/class/ee398a/handouts/papers/Moffat98ArithmCoding.pdf"
  }*/

static int ec_read_byte(ec_dec *_this){
  return _this->offs<_this->storage?_this->buf[_this->offs++]:0;
}

static int ec_read_byte_from_end(ec_dec *_this){
  return _this->end_offs<_this->storage?
   _this->buf[_this->storage-++(_this->end_offs)]:0;
}

/*Normalizes the contents of val and rng so that rng lies entirely in the
   high-order symbol.*/
static OPUS_INLINE void ec_dec_normalize(ec_dec *_this){
  /*If the range is too small, rescale it and input some bits.*/
  while(_this->rng<=EC_CODE_BOT){
    int sym;
    _this->nbits_total+=EC_SYM_BITS;
    _this->rng<<=EC_SYM_BITS;
    /*Use up the remaining bits from our last symbol.*/
    sym=_this->rem;
    /*Read the next value from the input.*/
    _this->rem=ec_read_byte(_this);
    /*Take the rest of the bits we need from this new symbol.*/
    sym=(sym<<EC_SYM_BITS|_this->rem)>>(EC_SYM_BITS-EC_CODE_EXTRA);
    /*And subtract them from val, capped to be less than EC_CODE_TOP.*/
    _this->val=((_this->val<<EC_SYM_BITS)+(EC_SYM_MAX&~sym))&(EC_CODE_TOP-1);
  }
}

void ec_dec_init(ec_dec *_this,unsigned char *_buf,opus_uint32 _storage){
  _this->buf=_buf;
  _this->storage=_storage;
  _this->end_offs=0;
  _this->end_window=0;
  _this->nend_bits=0;
  /*This is the offset from which ec_tell() will subtract partial bits.
    The final value after the ec_dec_normalize() call will be the same as in
     the encoder, but we have to compensate for the bits that are added there.*/
  _this->nbits_total=EC_CODE_BITS+1
   -((EC_CODE_BITS-EC_CODE_EXTRA)/EC_SYM_BITS)*EC_SYM_BITS;
  _this->offs=0;
  _this->rng=1U<<EC_CODE_EXTRA;
  _this->rem=ec_read_byte(_this);
  _this->val=_this->rng-1-(_this->rem>>(EC_SYM_BITS-EC_CODE_EXTRA));
  _this->error=0;
  /*Normalize the interval.*/
  ec_dec_normalize(_this);
}

static const opus_uint32 g_ec_recip[257]={
  0x00000000u, 0x00000000u, 0x80000000u, 0x55555556u, 0x40000000u, 0x33333334u, 0x2AAAAAABu, 0x24924925u,
  0x20000000u, 0x1C71C71Du, 0x1999999Au, 0x1745D175u, 0x15555556u, 0x13B13B14u, 0x12492493u, 0x11111112u,
  0x10000000u, 0x0F0F0F10u, 0x0E38E38Fu, 0x0D79435Fu, 0x0CCCCCCDu, 0x0C30C30Du, 0x0BA2E8BBu, 0x0B21642Du,
  0x0AAAAAABu, 0x0A3D70A4u, 0x09D89D8Au, 0x097B425Fu, 0x0924924Au, 0x08D3DCB1u, 0x08888889u, 0x08421085u,
  0x08000000u, 0x07C1F07Du, 0x07878788u, 0x07507508u, 0x071C71C8u, 0x06EB3E46u, 0x06BCA1B0u, 0x06906907u,
  0x06666667u, 0x063E7064u, 0x06186187u, 0x05F417D1u, 0x05D1745Eu, 0x05B05B06u, 0x0590B217u, 0x0572620Bu,
  0x05555556u, 0x0539782Au, 0x051EB852u, 0x05050506u, 0x04EC4EC5u, 0x04D4873Fu, 0x04BDA130u, 0x04A7904Bu,
  0x04924925u, 0x047DC120u, 0x0469EE59u, 0x0456C798u, 0x04444445u, 0x04325C54u, 0x04210843u, 0x04104105u,
  0x04000000u, 0x03F03F04u, 0x03E0F83Fu, 0x03D22636u, 0x03C3C3C4u, 0x03B5CC0Fu, 0x03A83A84u, 0x039B0AD2u,
  0x038E38E4u, 0x0381C0E1u, 0x03759F23u, 0x0369D037u, 0x035E50D8u, 0x03531DEDu, 0x03483484u, 0x033D91D3u,
  0x03333334u, 0x03291620u, 0x031F3832u, 0x03159722u, 0x030C30C4u, 0x03030304u, 0x02FA0BE9u, 0x02F14991u,
  0x02E8BA2Fu, 0x02E05C0Cu, 0x02D82D83u, 0x02D02D03u, 0x02C8590Cu, 0x02C0B02Du, 0x02B93106u, 0x02B1DA47u,
  0x02AAAAABu, 0x02A3A0FEu, 0x029CBC15u, 0x0295FAD5u, 0x028F5C29u, 0x0288DF0Du, 0x02828283u, 0x027C4598u,
  0x02762763u, 0x02702703u, 0x026A43A0u, 0x02647C6Au, 0x025ED098u, 0x02593F6Au, 0x0253C826u, 0x024E6A18u,
  0x02492493u, 0x0243F6F1u, 0x023EE090u, 0x0239E0D6u, 0x0234F72Du, 0x02302303u, 0x022B63CCu, 0x0226B903u,
  0x02222223u, 0x021D9EAEu, 0x02192E2Au, 0x0214D022u, 0x02108422u, 0x020C49BBu, 0x02082083u, 0x02040811u,
  0x02000000u, 0x01FC07F1u, 0x01F81F82u, 0x01F4465Au, 0x01F07C20u, 0x01ECC07Cu, 0x01E9131Bu, 0x01E573ADu,
  0x01E1E1E2u, 0x01DE5D6Fu, 0x01DAE608u, 0x01D77B66u, 0x01D41D42u, 0x01D0CB59u, 0x01CD8569u, 0x01CA4B31u,
  0x01C71C72u, 0x01C3F8F1u, 0x01C0E071u, 0x01BDD2B9u, 0x01BACF92u, 0x01B7D6C4u, 0x01B4E81Cu, 0x01B20365u,
  0x01AF286Cu, 0x01AC5702u, 0x01A98EF7u, 0x01A6D01Bu, 0x01A41A42u, 0x01A16D40u, 0x019EC8EAu, 0x019C2D15u,
  0x0199999Au, 0x01970E50u, 0x01948B10u, 0x01920FB5u, 0x018F9C19u, 0x018D3019u, 0x018ACB91u, 0x01886E60u,
  0x01861862u, 0x0183C978u, 0x01818182u, 0x017F4060u, 0x017D05F5u, 0x017AD221u, 0x0178A4C9u, 0x01767DCFu,
  0x01745D18u, 0x01724288u, 0x01702E06u, 0x016E1F77u, 0x016C16C2u, 0x016A13CEu, 0x01681682u, 0x01661EC7u,
  0x01642C86u, 0x01623FA8u, 0x01605817u, 0x015E75BCu, 0x015C9883u, 0x015AC057u, 0x0158ED24u, 0x01571ED4u,
  0x01555556u, 0x01539095u, 0x0151D07Fu, 0x01501502u, 0x014E5E0Bu, 0x014CAB89u, 0x014AFD6Bu, 0x0149539Fu,
  0x0147AE15u, 0x01460CBDu, 0x01446F87u, 0x0142D663u, 0x01414142u, 0x013FB014u, 0x013E22CCu, 0x013C995Bu,
  0x013B13B2u, 0x013991C3u, 0x01381382u, 0x013698E0u, 0x013521D0u, 0x0133AE46u, 0x01323E35u, 0x0130D191u,
  0x012F684Cu, 0x012E025Du, 0x012C9FB5u, 0x012B404Bu, 0x0129E413u, 0x01288B02u, 0x0127350Cu, 0x0125E228u,
  0x0124924Au, 0x01234568u, 0x0121FB79u, 0x0120B471u, 0x011F7048u, 0x011E2EF4u, 0x011CF06Bu, 0x011BB4A5u,
  0x011A7B97u, 0x01194539u, 0x01181182u, 0x0116E069u, 0x0115B1E6u, 0x011485F1u, 0x01135C82u, 0x0112358Fu,
  0x01111112u, 0x010FEF02u, 0x010ECF57u, 0x010DB20Bu, 0x010C9715u, 0x010B7E6Fu, 0x010A6811u, 0x010953F4u,
  0x01084211u, 0x01073261u, 0x010624DEu, 0x01051980u, 0x01041042u, 0x0103091Cu, 0x01020409u, 0x01010102u,
  0x01000000u
};

static OPUS_INLINE unsigned ec_decode_inl(ec_dec *_this,unsigned _ft){
  unsigned s;
  opus_uint32 rng=_this->rng;
  if(_ft>=2u && _ft<=256u){
    opus_uint32 q=(opus_uint32)(((opus_uint64)rng*g_ec_recip[_ft])>>32);
    if(q*_ft>rng)q--;
    _this->ext=q;
  } else {
    _this->ext=celt_udiv(rng,_ft);
  }
  s=(unsigned)(_this->val/_this->ext);
  return _ft-EC_MINI(s+1,_ft);
}

unsigned ec_decode(ec_dec *_this,unsigned _ft){
  return ec_decode_inl(_this,_ft);
}

unsigned ec_decode_bin(ec_dec *_this,unsigned _bits){
   unsigned s;
   _this->ext=_this->rng>>_bits;
   s=(unsigned)(_this->val/_this->ext);
   return (1U<<_bits)-EC_MINI(s+1U,1U<<_bits);
}

static OPUS_INLINE void ec_dec_update_inl(ec_dec *_this,unsigned _fl,unsigned _fh,unsigned _ft){
  opus_uint32 s;
  s=IMUL32(_this->ext,_ft-_fh);
  _this->val-=s;
  _this->rng=_fl>0?IMUL32(_this->ext,_fh-_fl):_this->rng-s;
  ec_dec_normalize(_this);
}

void ec_dec_update(ec_dec *_this,unsigned _fl,unsigned _fh,unsigned _ft){
  ec_dec_update_inl(_this,_fl,_fh,_ft);
}

static OPUS_INLINE opus_uint32 ec_dec_bits_inl(ec_dec *_this,unsigned _bits){
  ec_window   window;
  int         available;
  opus_uint32 ret;
  window=_this->end_window;
  available=_this->nend_bits;
  if((unsigned)available<_bits){
    do{
      window|=(ec_window)ec_read_byte_from_end(_this)<<available;
      available+=EC_SYM_BITS;
    }
    while(available<=EC_WINDOW_SIZE-EC_SYM_BITS);
  }
  ret=(opus_uint32)window&(((opus_uint32)1<<_bits)-1U);
  window>>=_bits;
  available-=_bits;
  _this->end_window=window;
  _this->nend_bits=available;
  _this->nbits_total+=_bits;
  return ret;
}

/*The probability of having a "one" is 1/(1<<_logp).*/
int ec_dec_bit_logp(ec_dec *_this,unsigned _logp){
  opus_uint32 r;
  opus_uint32 d;
  opus_uint32 s;
  int         ret;
  r=_this->rng;
  d=_this->val;
  s=r>>_logp;
  ret=d<s;
  if(!ret)_this->val=d-s;
  _this->rng=ret?s:r-s;
  ec_dec_normalize(_this);
  return ret;
}

int ec_dec_icdf(ec_dec *_this,const unsigned char *_icdf,unsigned _ftb){
  opus_uint32 r;
  opus_uint32 d;
  opus_uint32 s;
  opus_uint32 t;
  int         ret;
  s=_this->rng;
  d=_this->val;
  r=s>>_ftb;
  ret=-1;
  do{
    t=s;
    s=IMUL32(r,_icdf[++ret]);
  }
  while(d<s);
  _this->val=d-s;
  _this->rng=t-s;
  ec_dec_normalize(_this);
  return ret;
}

opus_uint32 ec_dec_uint(ec_dec *_this,opus_uint32 _ft){
  unsigned ft;
  unsigned s;
  int      ftb;
  /*In order to optimize EC_ILOG(), it is undefined for the value 0.*/
  celt_assert(_ft>1);
  _ft--;
  ftb=EC_ILOG(_ft);
  if(ftb>EC_UINT_BITS){
    opus_uint32 t;
    ftb-=EC_UINT_BITS;
    ft=(unsigned)(_ft>>ftb)+1;
    s=ec_decode_inl(_this,ft);
    ec_dec_update_inl(_this,s,s+1,ft);
    t=(opus_uint32)s<<ftb|ec_dec_bits_inl(_this,ftb);
    if(t<=_ft)return t;
    _this->error=1;
    return _ft;
  }
  else{
    _ft++;
    s=ec_decode_inl(_this,(unsigned)_ft);
    ec_dec_update_inl(_this,s,s+1,(unsigned)_ft);
    return s;
  }
}

opus_uint32 ec_dec_bits(ec_dec *_this,unsigned _bits){
  return ec_dec_bits_inl(_this,_bits);
}
