/* Stereograph 0.33b, 17/11/2003;
 * Graphics I/O functions;
 * Copyright (c) 2000-2003 by Fabian Januszewski <fabian.linux@januszewski.de>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 */


#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>
#include <limits.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <dlfcn.h>
#include <endian.h>
#include <string.h>
#include <strings.h>

#include <png.h>
#include <jpeglib.h>

#ifdef X11GUI
#include <X11/X.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysymdef.h>
#include <X11/keysym.h>
typedef unsigned long Pixel;
#endif /* X11GUI */

#include "renderer.h"
#include "gfxio.h"
#include "globals.h"

extern char **environ;

#define frand1() ((float)rand() / (float)RAND_MAX)
#define PI 3.14159265358979
#define DIRECT 0
#define AUXIL  1

typedef double point[3];
typedef void (*BFunction)(void);
typedef double (*ZFunction)(double x, double y);
typedef void (*PFunction)(point p, double x, double y);

static int skip_space_n_comments(FILE *ifile);
static int get_dec(FILE *ifile);
double max(double x, double y);
double min(double x, double y);
void init_graphic_window(int w, int h, int mode);
void translation(double a, double b, double c);
void scale(double a);
void rotation_angles(double theta, double phi, double psi);
void rotate(point p, point q);
void mesh(point *p, int h, int i, int j);
void put_pixel(int x, int y, int r, int g, int b);
void build(BFunction bfunct);
void light(ZFunction zfunct);
void graph(PFunction pfunct, double xi, double xs, int nx,
           double yi, double ys, int ny);
void set_range(char c, double u1, double u2);
void set_grey_levels(void);
void set_color_levels(void);
int fdata_to_GFX(float *datafield[5], struct GFX_DATA *gfx);
float c_sin(int a, float b);
void Sinline_Fill_H(float *dataline, int x1, int x2, int image_width);
void Sinline_Fill_H_flat(float *dataline, int x1, int x2, int image_width);
void Sinline_Fill_datafield_H(float *datafield, int image_width, int image_height);
void Sinline_Fill_V(float *dataline, int y1, int y2, int image_height, int image_width);
void Sinline_Fill_V_flat(float *dataline, int y1, int y2, int image_height, int image_width);
void Sinline_Fill_datafield_V(float *datafield, int image_width, int image_height);
void Sinline_merge_datafields_add(float *datafield, float *datafield1,
                                  float *datafield2, int count);
void Sinline_merge_datafields_mul(float *datafield, float *datafield1,
                                  float *datafield2, int count);

/* add a pair of triangles to a stereogram */
int GFX_AddTriangles(int x, int size, int width, struct GFX_DATA *gfx) {
	int z, y;
	for(y = 0; (y < size) && (y < gfx->Height); y++)
		for(z = 0; (z < (size - (y * 2))); z++)
			if(((y + x - (width/2) + z) >= 0) && ((y + x + width/2 + z) < gfx->Width))
				gfx->Data[(y * gfx->Width) + y + x - width/2 + z] = gfx->Data[(y * gfx->Width) + y + x + width/2 + z] = 0;

	return 0;
}


/* generates a random texture */
int GFX_Generate_RandomTexture(struct GFX_DATA *gfx, int width, int height, int type) {
	int a = 0, z;
	if(!gfx || width <= 0 || height <= 0 ||
	   (size_t)width > SIZE_MAX / (size_t)height / sizeof(*gfx->Data))
		return GFX_ERROR_MEMORY_PROBLEM;
	gfx->Data = (int*)malloc((size_t)width * (size_t)height * sizeof(*gfx->Data));
	if(gfx->Data) {
		srand((unsigned int)time(NULL));
		gfx->Width = width;
		gfx->Height = height;
		switch(type) {
			case GFX_TEX_BW:
				for(z = 0; z < (height * width); z++)
					gfx->Data[z] = (rand()&1) * 65793 * 255;
				break;
			case GFX_TEX_GRAYSCALE:
				for(z = 0; z < (height * width); z++)
					gfx->Data[z] = (rand()&255) * 65793;
				break;
			case GFX_TEX_COLORED:
				for(z = 0; z < (height * width); z++)
					gfx->Data[z] = (rand()&(65793 * 255));
				break;
                        case GFX_TEX_SINLINE:
                                a = GFX_Generate_SinlineTexture(gfx);
                                break;
        		default:
				free(gfx->Data);
				gfx->Data = NULL;
				if (stereograph_verbose) printf("FAILED\n");
				fprintf(stderr, "unsupported random texture type;\n");
				a = GFX_ERROR_UNSUPP_RANDOMTEX;
		}
	} else {
		if (stereograph_verbose) printf("FAILED\n");
		fprintf(stderr, "could not allocate memory for random texture;\n");
		a = GFX_ERROR_MEMORY_PROBLEM;
	}
	if(stereograph_verbose && !a) printf("done;\n");

	return a;
}


/* resizes a texture to the width of width pixels */
int GFX_Resize(struct GFX_DATA *gfx, int width) {
	int y;
	int *temp_gfx;

	/* only resize the gfx if necessary */
	if(!gfx)
		return GFX_ERROR_MEMORY_PROBLEM;
	if((width > 0) && (gfx->Width >= width)) {

	        if(stereograph_verbose) printf("resizing texture...");
		if(gfx->Height <= 0 || !gfx->Data ||
		   (size_t)gfx->Height > SIZE_MAX / (size_t)width / sizeof(*gfx->Data))
			return GFX_ERROR_MEMORY_PROBLEM;
		temp_gfx = (int*)malloc((size_t)gfx->Height * (size_t)width * sizeof(*gfx->Data));
		if(!temp_gfx) {
		        if(stereograph_verbose) printf("FAILED;\n");
			fprintf(stderr, "error allocating memory for texture!\n");
			return GFX_ERROR_MEMORY_PROBLEM;
		} else
		        for(y = 0; (y < gfx->Height); y++)
			        memcpy(temp_gfx + (size_t)y * (size_t)width,
			               gfx->Data + (size_t)gfx->Width * (size_t)y,
			               (size_t)width * sizeof(*gfx->Data));
		free(gfx->Data);
		gfx->Data = temp_gfx;
		gfx->Width = width;
		if(stereograph_verbose) printf("done;\n");

	}

	return 0;
}


/* inverts a base (gray scaled) image */
int GFX_Invert(struct GFX_DATA *gfx) {
	int z, r = 0, g = 0, b = 0;

	if(stereograph_verbose) printf("inverting base...");
	for(z = 0; z < (gfx->Width * gfx->Height); z++) {
		r = 255 -  (gfx->Data[z]        & 255);
		g = 255 - ((gfx->Data[z] >>  8) & 255);
		b = 255 - ((gfx->Data[z] >> 16) & 255);
		gfx->Data[z] = r + (g << 8) + (b << 16);
	}
	if(stereograph_verbose) printf("done;\n");

	return 0;
}


/* adjusts the base levels for transparent rendering */
int GFX_T_AdjustLevel(struct GFX_DATA *T_gfx, int T_layers, int T_level) {
	int t, z, r_t = 0, g_t = 0, b_t = 0, r = 0, g = 0, b = 0;

	if(stereograph_verbose) printf("ajdusting levels...");
	for(t = 1; t < T_layers; t++)
		for(z = 0; z < (T_gfx[0].Width * T_gfx[0].Height); z++) {
			r =  T_gfx[t - 1].Data[z]        & 255;
			g = (T_gfx[t - 1].Data[z] >>  8) & 255;
			b = (T_gfx[t - 1].Data[z] >> 16) & 255;
			r_t =  T_gfx[t].Data[z]        & 255;
			g_t = (T_gfx[t].Data[z] >>  8) & 255;
			b_t = (T_gfx[t].Data[z] >> 16) & 255;
			switch (T_level) {
				case GFX_T_NO_LEVEL:
					break;
				case GFX_T_BACK_LEVEL:
					if(!r_t && !g_t && !b_t) {
						r_t = r;
						g_t = g;
						b_t = b;
					}
					break;
				case GFX_T_TOP_LEVEL:
					if((r_t + g_t + b_t) < (r + g + b)) {
						r_t = r;
						g_t = g;
						b_t = b;
					}
					break;
				default :
					if(stereograph_verbose) printf("FAILED\n");
					fprintf(stderr, "Unimplemented transparency level;\n");
					return GFX_ERROR_UNSUPP_T_LEVEL;
			}
			T_gfx[t].Data[z] = r_t + (g_t << 8) + (b_t << 16);
		}
	if(stereograph_verbose) printf("done;\n");

	return 0;
}


/* reads a png or targa file */
int GFX_Read_File (char *file_name, struct GFX_DATA *gfx)
{
	int a;
	FILE *ifile = NULL;
	unsigned char check_header[8];

	ifile = fopen(file_name, "rb");

	if(ifile == NULL) {
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "loading gfx data...FAILED;\n");
		fprintf(stderr, "cannot open file '%s'!\n", file_name);
		return GFX_ERROR_READ_ERROR;
	} else {
		a = GFX_Identify_File(ifile, check_header);
		switch (a) {
			case GFX_IO_JPG :
				a = GFX_Read_JPG(ifile, check_header, gfx);
				break;		   
			case GFX_IO_PNG :
				a = GFX_Read_PNG(ifile, check_header, gfx);
				break;
			case GFX_IO_TARGA :
				a = GFX_Read_TARGA(ifile, check_header, gfx);
				break;
			case GFX_IO_PPM :
				a = GFX_Read_PPM(ifile, check_header, gfx);
				break;
			case GFX_IO_C :
				a = GFX_Read_C(ifile, file_name, check_header, gfx);
				break;		   
		}
	}

	fclose(ifile);
	ifile = NULL;
	if(!a && stereograph_verbose) printf("gfx data read (%i*%i);\n", gfx->Width, gfx->Height);

	return a;
}


/* writes a png, ppm or targa file */
int GFX_Write_File (char *file_name, int output_format, struct GFX_DATA *gfx)
{
	int a;
	int close_output = 0;
	FILE *ofile = NULL;

	if(stereograph_verbose)
		printf("saving '%s' (%i*%i)...", file_name ? file_name : "(stdout)",
		       gfx->Width, gfx->Height);

	if(!file_name)
		ofile = stdout;
	else {
		ofile = fopen(file_name, "wb");
		close_output = 1;
	}

	if(ofile == NULL) {
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED;\n");
		fprintf(stderr, "cannot create file %s!\n", file_name);
		return -1;
	}

	switch (output_format) {
#ifdef X11GUI	   
	        case GFX_IO_X11 :
		        a = GFX_Write_X11(ofile, gfx);
			break;
#endif /* X11GUI */	   
		case GFX_IO_TARGA :
			a = GFX_Write_TARGA(ofile, gfx);
			break;
		case GFX_IO_JPG :
			a = GFX_Write_JPG(ofile, gfx);
			break;
		case GFX_IO_PNG :
			a = GFX_Write_PNG(ofile, gfx);
			break;	   
		case GFX_IO_PPM :
			a = GFX_Write_PPM(ofile, gfx);
			break;
	        default :
			if(file_name && strlen(file_name) >= 4) {
				if(!strcmp(file_name + strlen(file_name) - 4, ".tga"))
					a = GFX_Write_TARGA(ofile, gfx);
				else if(!strcmp(file_name + strlen(file_name) - 4, ".png"))
					a = GFX_Write_PNG(ofile, gfx);
				else if(!strcmp(file_name + strlen(file_name) - 4, ".ppm"))
					a = GFX_Write_PPM(ofile, gfx);
				else {
					if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED;\n");
					fprintf(stderr, "unsupported output format!\n");
					a = GFX_ERROR_UNSUPP_FORMAT;
				}
			} else {
				if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED;\n");
				fprintf(stderr, "unsupported output format!\n");
				a = GFX_ERROR_UNSUPP_FORMAT;
			}       	
	}

	if(close_output && fclose(ofile) != 0 && a == 0)
		a = GFX_ERROR_WRITE_ERROR;
	ofile = NULL;

	return a;
}




/*** gfxio internals ***/
int GFX_Identify_File(FILE *ifile, unsigned char *check_header) {

	if(fread(check_header, sizeof(char), 2, ifile) != 2) {
		if(stereograph_verbose) printf("FAILED!\n"); else fprintf(stderr, "reading gfx data...FAILED;\n");
		fprintf(stderr, "cannot read header! (file corrupt?)\n");
		return GFX_ERROR_READ_ERROR;
	} else if((check_header[0] == 'P') && ((check_header[1] == '3') || (check_header[1] == '6')))
		return GFX_IO_PPM;
        else if((check_header[0] == '/') && ((check_header[1] == '*')))
		return GFX_IO_C;					     
	else {
		if(fread(check_header + 2, sizeof(char), 6, ifile) != 6) {
			if(stereograph_verbose) printf("FAILED!\n"); else fprintf(stderr, "reading gfx data...FAILED;\n");
			fprintf(stderr, "cannot read header! (file corrupt?)\n");
			return GFX_ERROR_READ_ERROR;
		} else {
		        if(!png_sig_cmp(check_header, 0, 8))
				return GFX_IO_PNG;
			else
			        if(check_header[0] == 0xff && check_header[1] == 0xd8 &&
				   (!strncasecmp((const char *)check_header + 6, "jf", 2) ||
                            !strncasecmp((const char *)check_header + 6, "ex", 2)))
				return GFX_IO_JPG;
                        else
				return GFX_IO_TARGA;
		}
	}
	if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED\n");
	fprintf(stderr, "cannot identify gfx file, unsupported format!\n");

	return GFX_ERROR_UNSUPP_FORMAT;
}

static int skip_space_n_comments(FILE *ifile) {
	int a;

	if(!ifile || ferror(ifile) || feof(ifile))
		return -1;

	while((a = fgetc(ifile)) != EOF) {
		if(isspace((unsigned char)a))
			continue;
		if(a == '#') {
			while((a = fgetc(ifile)) != EOF && a != '\n')
				;
			if(a == EOF)
				return -1;
			continue;
		}
		return ungetc(a, ifile) == EOF ? -1 : 0;
	}
	return -1;
}

static int get_dec(FILE *ifile) {
	int a, value = 0, has_digits = 0;

	while((a = fgetc(ifile)) != EOF && isdigit((unsigned char)a)) {
		int digit = a - '0';
		if(value > (INT_MAX - digit) / 10)
			return -1;
		value = value * 10 + digit;
		has_digits = 1;
	}
	if(a != EOF && ungetc(a, ifile) == EOF)
		return -1;
	return has_digits ? value : -1;
}

double CONV_RAD=M_PI/180;

int color_range=765;
int auxil=DIRECT;

int width=0, height=0;
int *pixel_color = NULL;
struct GFX_DATA *global_gfx;
double X1=-1.0, X2=1.0, Y1=-1.0, Y2=1.0, Z1=-1.0, Z2=1.0;
double ratio_x=1.0, ratio_y=1.0, ratio_z=1.0;
double m_rot[12]={1,0,0,0,0,1,0,0,0,0,1,0};

double max(double x, double y)
{
   if(x>=y) return x; else return y;
}

double min(double x, double y)
{
   if(x<=y) return x; else return y;
}

void init_graphic_window(int w, int h, int mode)
{
     size_t pixels;
     int *data, *colors = NULL;

     if (!global_gfx || w <= 0 || h <= 0 ||
         (size_t)w > SIZE_MAX / (size_t)h / sizeof(*data)) {
         fprintf(stderr, "cannot initialize graphics window with invalid dimensions or target\n");
         width = height = 0;
         auxil = 0;
         pixel_color = NULL;
         return;
     }

     pixels = (size_t)w * (size_t)h;
     data = (int *)calloc(pixels, sizeof(*data));
     if (mode)
         colors = (int *)calloc(pixels, sizeof(*colors));
     if (!data || (mode && !colors)) {
         fprintf(stderr, "cannot allocate graphics window data\n");
         free(data);
         free(colors);
         width = height = 0;
         auxil = 0;
         pixel_color = NULL;
         return;
     }

     width = w;
     height = h;
     auxil = mode;
     global_gfx->Width = width;
     global_gfx->Height = height;
     global_gfx->Data = data;
     pixel_color = mode ? colors : data;
}

void translation(double a, double b, double c)
{
   m_rot[3] = a;   
   m_rot[7] = b;   
   m_rot[11] = c;   
}

void scale(double a)
{
int i;

   for (i=0; i<=11; i++) m_rot[i] *= a;   
}

void rotation_angles(double theta, double phi, double psi)
{
double ca,cb,cc, sa,sb,sc;

   ca=theta*CONV_RAD;
   cb=phi*CONV_RAD;
   cc=psi*CONV_RAD;

   sa=sin(ca); ca=cos(ca);
   sb=sin(cb); cb=cos(cb);
   sc=sin(cc); cc=cos(cc);

   m_rot[0] = ca*cb;
   m_rot[1] = -sa*cc-ca*sb*sc;
   m_rot[2] = sa*sc-ca*sb*cc;

   m_rot[4] = sa*cb;
   m_rot[5] = ca*cc-sa*sb*sc;
   m_rot[6] = -ca*sc-sa*sb*cc;

   m_rot[8] = sb;
   m_rot[9] = cb*sc;
   m_rot[10]= cb*cc;

}

void rotate(point p, point q)
{
int i,j;
   for(i=0; i<=2; i++)
     {
     j=4*i;
     q[i] = m_rot[j]*p[0]+m_rot[j+1]*p[1]+m_rot[j+2]*p[2]+m_rot[j+3];
     }
}

void mesh(point *p, int h, int i, int j)
{
point a[3];
double ca,cb,cc,cd, delta, s,t, adds,addt, x, y, z0,z1,z2;
int u1, u2, v1, v2;
int k,l,m;

   rotate(p[h],a[0]);
   rotate(p[i],a[1]);
   rotate(p[j],a[2]);

   u1=width; u2=-1;
   v1=height; v2=-1;

   for(k=0; k<=2; k++)
     {
     l=(int)((a[k][0]-X1)/ratio_x);
     if(l<u1) u1=l;
     if(l>u2) u2=l;
     l=(int)((Y2-a[k][1])/ratio_y);
     if(l<v1) v1=l;
     if(l>v2) v2=l;
     }

    if(u1<0) u1=0;
    if(u2>=width) u2=width-1;
    if(v1<0) v1=0;
    if(v2>=height) v2=height-1;
    if(u1>u2 || v1>v2) return;

    z0 = a[0][2];
    z1 = a[1][2]-z0;
    z2 = a[2][2]-z0;

    z0 = (z0-Z1)*ratio_z;
    z1 = z1*ratio_z;
    z2 = z2*ratio_z;

    delta = (a[1][0]-a[0][0])*(a[2][1]-a[0][1]) 
                      - (a[1][1]-a[0][1])*(a[2][0]-a[0][0]);
    if (fabs(delta)<1E-5) return;
    
    delta=1/delta;
    ca = (a[2][1]-a[0][1])*delta;
    cb = (a[0][0]-a[2][0])*delta;
    cc = (a[0][1]-a[1][1])*delta;
    cd = (a[1][0]-a[0][0])*delta;
    adds = ca*ratio_x;
    addt = cc*ratio_x;

    for(l=v1; l<=v2; l++) 
      {
      x = X1 + u1*ratio_x - a[0][0];
      y = Y2 - l*ratio_y - a[0][1];
      s = ca*x + cb*y;
      t = cc*x + cd*y;
      for(k=u1; k<=u2; k++)
	{
        if (s>=-0.0001 && t>=-0.0001 && s+t<=1.0001)
	  {
          m = (int) (z0 + s*z1 + t*z2);
          if (m<0) m=0;
          if (m>color_range) m=color_range;
          if (m>pixel_color[k+l*width]) pixel_color[k+l*width] = m;
	  }
        s = s + adds;
        t = t + addt;
        }
      }
}

extern void put_pixel(int x, int y, int r, int g, int b)
{
	pixel_color[x+y*width] = r + (g<<8) + (b<<16);
}

void build(BFunction bfunct)
{
   bfunct();
}

void light(ZFunction zfunct)
{
int i, j;
int k;
double x,y;

   for(j=0; j<height; j++) 
   {
     y = Y2-ratio_y*j;
     for(i=0; i<width; i++)
     {
        x = ratio_x*i+X1;
        k = (int)((zfunct(x,y)-Z1)*ratio_z);
        if (k<0) k=0;
        if (k>color_range) k=color_range;
        if (k>pixel_color[i+j*width]) pixel_color[i+j*width] = k;
     }
   }
}

void graph(PFunction pfunct, double xi, double xs, int nx, 
                             double yi, double ys, int ny)
{
int i, j, l;
double hx,hy;
point p[4];

   if(nx<=0 || ny<=0) return;

   hx = (xs-xi)/nx;
   hy = (ys-yi)/ny;

   for(j=0; j<ny; j++) 
     {
     for(l=0; l<=1; l++)
         pfunct(p[l],xi,yi+(j+l)*hy);

     for(i=1; i<=nx; i++)
         {
	 memcpy(p[2], p[0], sizeof(point));
         memcpy(p[3], p[1], sizeof(point)); 
         for(l=0; l<=1; l++)
            pfunct(p[l], xi+i*hx,yi+(j+l)*hy);
         mesh(p,0,1,2); mesh(p,1,2,3);
         }
     }
}

void set_range(char c, double u1, double u2)
{
     if (width == 0 || height == 0) {
	fprintf(stderr, "init_graphic_window() should be used first !!\n");
	return;
     }
   
     if (c == 'x') {
	X1 = u1;
   	X2 = u2;
        ratio_x = (X2-X1)/(double)width;
        if (ratio_x == 0)
	    fprintf(stderr, "Values x1=%g, x2=%g invalid\n", X1, X2);
     } else
     if (c == 'y') {
	Y1 = u1;
   	Y2 = u2;
        ratio_y = (Y2-Y1)/(double)height;
        if (ratio_y == 0)
	    fprintf(stderr, "Values y1=%g, y2=%g invalid\n", Y1, Y2);
     } else
     if (c == 'z') {
	Z1 = u1;
   	Z2 = u2;
        ratio_z = Z2-Z1;
        if (ratio_z<=0)
	    fprintf(stderr, "Values z1=%g, z2=%g invalid\n", Z1, Z2);	
        else 
            ratio_z = ((double)color_range)/ratio_z;
     }   
}

void set_grey_levels(void)
{
    int x, y, k, p;

    if (!global_gfx || !global_gfx->Data || !pixel_color) {
        fprintf(stderr, "graphics window is not initialized\n");
        return;
    }
   
    for (y=0; y<height; y++)
    for (x=0; x<width; x++) {
        k = x + y*width;
        p = pixel_color[k];
        if (p)
            global_gfx->Data[k] = (p/3) + (((p+1)/3)<<8) + (((p+2)/3)<<16);
    }
}

void set_color_levels(void)
{
	size_t pixels;

    if (!auxil) return;
    if (!global_gfx || !global_gfx->Data || !pixel_color) {
        fprintf(stderr, "graphics window is not initialized\n");
        return;
    }
    pixels = (size_t)width * (size_t)height;
    memcpy(global_gfx->Data, pixel_color, pixels * sizeof(*global_gfx->Data));
}


static int run_program(char *const arguments[])
{
    pid_t child;
    int status;
    int result = posix_spawnp(&child, arguments[0], NULL, NULL, arguments, environ);

    if (result != 0) {
        errno = result;
        perror(arguments[0]);
        return -1;
    }

    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            perror("waitpid");
            return -1;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "compiler exited unsuccessfully\n");
        return -1;
    }
    return 0;
}

int GFX_Read_C (FILE *ifile, char *file_name, unsigned char *check_header, struct GFX_DATA *gfx)
{
    void *dl_handle = NULL;
    void (*iproc)(void);
    void *process_symbol;
    char temp_dir[] = "/tmp/stereograph-XXXXXX";
    char module_path[PATH_MAX];
    char include_arg[PATH_MAX];
    const char *include_dir = stereograph_include_dir ? stereograph_include_dir : ".";
    char *compile_args[] = {
        "gcc", "-shared", "-fPIC", "-I.", "-I./include",
        include_arg, file_name, "-o", module_path, NULL
    };
    int module_path_len, include_arg_len;

    (void)ifile;
    (void)check_header;
    global_gfx = gfx;

    if (!mkdtemp(temp_dir)) {
        perror("mkdtemp");
        return -1;
    }
    module_path_len = snprintf(module_path, sizeof(module_path), "%s/module.so", temp_dir);
    include_arg_len = snprintf(include_arg, sizeof(include_arg), "-I%s", include_dir);
    if (module_path_len < 0 || (size_t)module_path_len >= sizeof(module_path) ||
        include_arg_len < 0 || (size_t)include_arg_len >= sizeof(include_arg)) {
        fprintf(stderr, "C script path is too long\n");
        rmdir(temp_dir);
        return -1;
    }
    if (run_program(compile_args) != 0) {
        unlink(module_path);
        rmdir(temp_dir);
        return -1;
    }

    dl_handle = dlopen(module_path, RTLD_LAZY);
    if (!dl_handle) {
       fprintf(stderr, "Couldn't load compiled C procedure: %s\n", dlerror());
       unlink(module_path);
       rmdir(temp_dir);
       return -1;
    }
   
    (void)dlerror();
    process_symbol = dlsym(dl_handle, "process");
    {
        const char *error = dlerror();
        if (error || !process_symbol) {
            if (error)
                fprintf(stderr, "Error: %s\n", error);
            fprintf(stderr, "Couldn't load process() in dynamic procedure !!\n");
            dlclose(dl_handle);
            unlink(module_path);
            rmdir(temp_dir);
            return -1;
        }
    }
    if (sizeof(iproc) != sizeof(process_symbol)) {
        fprintf(stderr, "unsupported function pointer representation\n");
        dlclose(dl_handle);
        unlink(module_path);
        rmdir(temp_dir);
        return -1;
    }
    memcpy(&iproc, &process_symbol, sizeof(iproc));
   
    iproc();
    dlclose(dl_handle);
    unlink(module_path);
    rmdir(temp_dir);

    if (auxil && pixel_color) {
       free(pixel_color);
       pixel_color = NULL;
    }
   
    return 0;
}

struct error_mgr {
    struct jpeg_error_mgr pub;	/* "public" fields */
    jmp_buf setjmp_buffer;	/* for return to caller */
};

static struct error_mgr jerr;
typedef struct error_mgr *error_ptr;

/*
 * Here's the routine that will replace the standard error_exit method:
 */
static void
error_exit(j_common_ptr cinfo)
{
    char buf[JMSG_LENGTH_MAX];
      
    /* cinfo->err really points to a my_error_mgr struct, so coerce pointer */
    error_ptr err = (error_ptr) cinfo->err;

    cinfo->err->format_message(cinfo, buf);
    fprintf(stderr, "%s\n", buf);

    /* Return control to the setjmp point */
    longjmp(err->setjmp_buffer, 1);
}

int GFX_Read_JPG (FILE *ifile, unsigned char *check_header, struct GFX_DATA *gfx)
{
    int x, y, z;
    struct jpeg_decompress_struct cinfo;
    size_t row_stride, pixels;
    JSAMPROW scanline[1];
    unsigned char *buffer;

    (void)check_header;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = error_exit;

    if (setjmp(jerr.setjmp_buffer)) {
	/* If we get here, the JPEG code has signaled an error.
	 * We need to clean up the JPEG object, close the input file,
	 * and return.
	 */
	jpeg_destroy_decompress(&cinfo);
	return GFX_ERROR_LIBJPG;
    }
    jpeg_create_decompress(&cinfo);
    fseek(ifile, 0, SEEK_SET);
    jpeg_stdio_src(&cinfo, ifile);
    jpeg_read_header(&cinfo, TRUE);
    jpeg_start_decompress(&cinfo);

    if (!cinfo.output_width || !cinfo.output_height ||
        cinfo.output_width > INT_MAX || cinfo.output_height > INT_MAX ||
        (size_t)cinfo.output_width >
            SIZE_MAX / (size_t)cinfo.output_height / sizeof(*gfx->Data)) {
        jpeg_destroy_decompress(&cinfo);
        return GFX_ERROR_LIBJPG;
    }

    gfx->Width = (int)cinfo.output_width;
    gfx->Height = (int)cinfo.output_height;
    pixels = (size_t)gfx->Width * (size_t)gfx->Height;

    if (cinfo.jpeg_color_space == JCS_GRAYSCALE) {
	row_stride = gfx->Width;
    } else {
#if SIZE_MAX <= UINT32_MAX
	if (gfx->Width > INT_MAX / 3) {
	    jpeg_destroy_decompress(&cinfo);
	    return GFX_ERROR_LIBJPG;
	}
#endif
	row_stride = (size_t)gfx->Width * 3;
    }

    buffer = malloc(row_stride);
    scanline[0] = (JSAMPROW) buffer;
    gfx->Data = (int*)malloc(pixels * sizeof(*gfx->Data));
    if (!buffer || !gfx->Data) {
        free(buffer);
        free(gfx->Data);
        gfx->Data = NULL;
        jpeg_destroy_decompress(&cinfo);
        return GFX_ERROR_MEMORY_PROBLEM;
    }

    cinfo.quantize_colors = FALSE;
    z = 0;
    while (cinfo.output_scanline < (JDIMENSION)gfx->Height) {
	(void) jpeg_read_scanlines(&cinfo, scanline, (JDIMENSION) 1);
        y = 0;
        /* fprintf(stderr, "JPEG : %d\n", cinfo.output_scanline); */
        if (cinfo.jpeg_color_space == JCS_GRAYSCALE)
	for(x = 0; x < gfx->Width; x++) {
	   gfx->Data[z] = buffer[y++] * 65793; /* 65536 + 256 + 1 */
	   z++;
	}
       	else
	for(x = 0; x < gfx->Width; x++) {
	   gfx->Data[z] = buffer[y++];
	   gfx->Data[z] += buffer[y++] << 8;	   
	   gfx->Data[z] += buffer[y++] << 16;
	   z++;
        }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    free(buffer);

    if (jerr.pub.num_warnings > 0) {	/* XXX */
	fprintf(stderr, "JPEG image may be corrupted\n");
	longjmp(jerr.setjmp_buffer, 1);
        return GFX_ERROR_LIBJPG;
    }
    return 0;   
}

   
int GFX_Read_PPM (FILE *ifile, unsigned char *check_header, struct GFX_DATA *gfx)
{
	int a, c_max, max_value;
	size_t z, pixels;

	if(skip_space_n_comments(ifile) < 0)
		return GFX_ERROR_READ_ERROR;
	gfx->Width = get_dec(ifile);
	if(gfx->Width <= 0 || skip_space_n_comments(ifile) < 0)
		return GFX_ERROR_READ_ERROR;
	gfx->Height = get_dec(ifile);
	if(gfx->Height <= 0 ||
	   (size_t)gfx->Width > SIZE_MAX / (size_t)gfx->Height / sizeof(*gfx->Data))
		return GFX_ERROR_READ_ERROR;
	pixels = (size_t)gfx->Width * (size_t)gfx->Height;

	gfx->Data = (int*)malloc(pixels * sizeof(*gfx->Data));
	if(!gfx->Data) {
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED;\n");
		fprintf(stderr, "error allocating memory for image dimensions of %i * %i pixels in 32 bit\n", gfx->Width, gfx->Height);
		return GFX_ERROR_MEMORY_PROBLEM;
	}

	if(skip_space_n_comments(ifile) < 0)
		goto invalid_ppm;
	max_value = get_dec(ifile);
	if(max_value <= 0 || max_value > 255)
		goto invalid_ppm;
	c_max = 255 / max_value;

	if(check_header[1] == '3') {
		for(z = 0; z < pixels; z++) {
			if(skip_space_n_comments(ifile) < 0)
				goto invalid_ppm;
			a = get_dec(ifile);
			if(a < 0 || a > max_value)
				goto invalid_ppm;
			gfx->Data[z] = a * c_max;
			if(skip_space_n_comments(ifile) < 0)
				goto invalid_ppm;
			a = get_dec(ifile);
			if(a < 0 || a > max_value)
				goto invalid_ppm;
			gfx->Data[z] += (a * c_max) << 8;
			if(skip_space_n_comments(ifile) < 0)
				goto invalid_ppm;
			a = get_dec(ifile);
			if(a < 0 || a > max_value)
				goto invalid_ppm;
			gfx->Data[z] += (a * c_max) << 16;
		}
	} else if (check_header[1] == '6') {
		a = fgetc(ifile);
		if(a == EOF || !isspace((unsigned char)a))
			goto invalid_ppm;
		if(a == '\r') {
			int next = fgetc(ifile);
			if(next != '\n' && next != EOF && ungetc(next, ifile) == EOF)
				goto invalid_ppm;
		}
		for(z = 0; z < pixels; z++) {
			a = fgetc(ifile);
			if(a == EOF)
				goto invalid_ppm;
			gfx->Data[z] = a * c_max;
			a = fgetc(ifile);
			if(a == EOF)
				goto invalid_ppm;
			gfx->Data[z] += (a * c_max) << 8;
			a = fgetc(ifile);
			if(a == EOF)
				goto invalid_ppm;
			gfx->Data[z] += (a * c_max) << 16;
		}
	} else {
		if (stereograph_verbose) printf("FAILED\n");
		fprintf(stderr, "unknown PPM magic!\n");
		free(gfx->Data);
		gfx->Data = NULL;
		return GFX_ERROR_UNSUPP_FORMAT;
	}

	return 0;

invalid_ppm:
	free(gfx->Data);
	gfx->Data = NULL;
	fprintf(stderr, "invalid or truncated PPM image\n");
	return GFX_ERROR_READ_ERROR;
}


int GFX_Read_PNG (FILE *ifile, unsigned char *check_header, struct GFX_DATA *gfx)
{
	png_voidp user_error_ptr = NULL;
	png_structp png_ptr;
	png_infop info_ptr;
	png_infop end_info;
	int bit_depth, color_type, interlace_type, interlace_passes;
	png_uint_32 image_width, image_height;
	size_t z, pixels, row_count;

	(void)check_header;
	gfx->Data = NULL;
#if __BYTE_ORDER == __BIG_ENDIAN
        int p;
        unsigned char r, g, b;
#endif

	/* checking png header */
	png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, user_error_ptr, NULL, NULL);
	if (!png_ptr) {
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED\n");
		fprintf(stderr, "cannot create png read struct!\n");
		return GFX_ERROR_LIBPNG;
	}
	info_ptr = png_create_info_struct(png_ptr);
	if (!info_ptr) {
		png_destroy_read_struct(&png_ptr, (png_infopp)NULL, (png_infopp)NULL);
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED\n");
		fprintf(stderr, "cannot create png info struct!\n");
		return GFX_ERROR_LIBPNG;
	}
	end_info = png_create_info_struct(png_ptr);
	if (!end_info) {
		png_destroy_read_struct(&png_ptr, &info_ptr, (png_infopp)NULL);
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED\n");
		fprintf(stderr, "cannot create png (end) info struct!\n");
		return GFX_ERROR_LIBPNG;
	}
		
	/* libpng error handling */
	if (setjmp(png_jmpbuf(png_ptr))) {
		free(gfx->Data);
		gfx->Data = NULL;
		png_destroy_read_struct(&png_ptr, &info_ptr, &end_info);
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED\n");
		fprintf(stderr, "libpng reported an error!\n");
		return GFX_ERROR_LIBPNG;
	}
		

	/* setting up file pointer */
	png_init_io(png_ptr, ifile);
	/* the offset created by the png check */
	png_set_sig_bytes(png_ptr, 8);
		
		/* setting up alpha channel for non-transparency */
		/* png_set_invert_alpha(png_ptr); */
		
		/* okay, let's get the full header now */
	png_read_info(png_ptr, info_ptr);

		png_get_IHDR(png_ptr, info_ptr, NULL, NULL, &bit_depth, &color_type, &interlace_type, NULL, NULL);

		/* general format conversions */

		/* handle lower bit rates */
		/*if (color_type == PNG_COLOR_TYPE_PALETTE && bit_depth <= 8)
			png_set_expand(png_ptr);
		if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth <= 8)
			png_set_expand(png_ptr);
		if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS))*/
			png_set_expand(png_ptr);
		
		/* reduce from 16 bits/channel to 8 bits */
			/* correct use of little endian */
		/* if (bit_depth == 16) { */
		#if __BYTE_ORDER != __BIG_ENDIAN
		png_set_swap(png_ptr);  // swap byte pairs to little endian
		#endif
		png_set_strip_16(png_ptr);
		/* } */


		/* if it's a gray scale, convert it to RGB */
		/* if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA) */
			png_set_gray_to_rgb(png_ptr);

		/* convert indexed to full 32 bit RGBA */
		/* if (color_type == PNG_COLOR_TYPE_RGB) */
		png_set_filler(png_ptr, 0, PNG_FILLER_AFTER);

		/* activate libpng interlace handling */
		interlace_passes = png_set_interlace_handling(png_ptr);

		/* okay, final info set up */
		png_read_update_info(png_ptr, info_ptr);

		image_width = png_get_image_width(png_ptr, info_ptr);
		image_height = png_get_image_height(png_ptr, info_ptr);
		if(image_width == 0 || image_height == 0 ||
		   image_width > INT_MAX || image_height > INT_MAX ||
		   (size_t)image_width > SIZE_MAX / (size_t)image_height / sizeof(*gfx->Data) ||
		   interlace_passes <= 0 ||
		   (size_t)image_height > SIZE_MAX / (size_t)interlace_passes) {
			png_destroy_read_struct(&png_ptr, &info_ptr, &end_info);
			return GFX_ERROR_READ_ERROR;
		}
		gfx->Width = (int)image_width;
		gfx->Height = (int)image_height;
		pixels = (size_t)gfx->Width * (size_t)gfx->Height;
		row_count = (size_t)gfx->Height * (size_t)interlace_passes;

		gfx->Data = (int*)malloc(pixels * sizeof(*gfx->Data));
		if(!gfx->Data) {
			png_destroy_read_struct(&png_ptr, &info_ptr, &end_info);
			if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "reading gfx data...FAILED;\n");
			fprintf(stderr, "error allocating memory for image dimensions of %i * %i pixels in 32 bit\n", gfx->Width, gfx->Height);
			return GFX_ERROR_MEMORY_PROBLEM;
		}

		/* alternatively read it row by row, interlacing as expected */
		for(z = 0; z < row_count; z++)
			png_read_row(png_ptr, (void *)(gfx->Data +
				((z % (size_t)gfx->Height) * (size_t)gfx->Width)), NULL);
#if __BYTE_ORDER == __BIG_ENDIAN
		for(z = 0; z < pixels; z++) {
		        p = gfx->Data[z];
		        r = (p>>24)&255;
		        g = (p>>16)&255;
		        b = p>>8;
			gfx->Data[z] = r + (g<<8) + (b<<16);
		}
#endif

		png_destroy_read_struct(&png_ptr, &info_ptr, &end_info);
		/* that's it */		
	//}
	return 0;
}

int GFX_Write_JPG (FILE *ofile, struct GFX_DATA *gfx)
{
    struct jpeg_compress_struct cinfo;
    int i, z, p;
    size_t row_bytes;
    JSAMPROW scanline[1];
    unsigned char *d, *buffer = NULL;

    if(gfx->Width <= 0 || gfx->Height <= 0 ||
       (size_t)gfx->Width > SIZE_MAX / 3)
        return GFX_ERROR_MEMORY_PROBLEM;
    row_bytes = (size_t)gfx->Width * 3;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = error_exit;

    if (setjmp(jerr.setjmp_buffer)) {
	/* If we get here, the JPEG code has signaled an error.
	 * We need to clean up the JPEG object, close the output file,
	 * and return.
	 */
	jpeg_destroy_compress(&cinfo);
	return GFX_ERROR_LIBJPG;
    }
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, ofile);

    cinfo.image_width = gfx->Width;
    cinfo.image_height = gfx->Height;

    cinfo.in_color_space = JCS_RGB;
    cinfo.input_components = 3;
    buffer = malloc(row_bytes);
    if (!buffer)
        return GFX_ERROR_MEMORY_PROBLEM;
   
    jpeg_set_defaults(&cinfo);
    jpeg_start_compress(&cinfo, TRUE);
    scanline[0] = buffer;
    z = 0;

    while (cinfo.next_scanline < cinfo.image_height) {
	/*
	 * If we have a greyscale or TrueColor image, just feed
	 * the raw data to the JPEG routine. Otherwise, we must
	 * build an array of RGB triples in 'buffer'.
	 */
        d = buffer;
	for (i = 0; i < gfx->Width; ++i) {
	    p = gfx->Data[z];
	    z++;
	    *d++ = p&255;
	    *d++ = (p>>8)&255;
	    *d++ = (p>>16)&255;
        }
	jpeg_write_scanlines(&cinfo, scanline, (JDIMENSION) 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    free(buffer);

    if (jerr.pub.num_warnings > 0) {	/* XXX */
	fprintf(stderr, "JPEG warning, image may be corrupted\n");
	longjmp(jerr.setjmp_buffer, 1);
    }
    return 0;   
}

int GFX_Write_PNG (FILE *ofile, struct GFX_DATA *gfx)
{
	png_voidp user_error_ptr = NULL;
	png_structp png_ptr;
	png_infop info_ptr;

	int z;
#if __BYTE_ORDER == __BIG_ENDIAN
        int p, h, u;
        unsigned char *ptr;
#endif

	/* initializing */
	png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, user_error_ptr, NULL, NULL);
	if (!png_ptr) {
       		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED\n");
        	fprintf(stderr, "cannot create png write struct!\n");
		return GFX_ERROR_LIBPNG;
	}
	info_ptr = png_create_info_struct(png_ptr);
	if (!info_ptr) {
		png_destroy_write_struct(&png_ptr, (png_infopp)NULL);
       		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED\n");
        	fprintf(stderr, "cannot create png info struct!\n");
		return GFX_ERROR_LIBPNG;
	}
		
	/* libpng error handling */
	if (setjmp(png_jmpbuf(png_ptr))) {
		png_destroy_write_struct(&png_ptr, &info_ptr);
       		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED\n");
        	fprintf(stderr, "libpng reported an error!\n");
		return GFX_ERROR_LIBPNG;
	}
		
	/* setting up file pointer */
	png_init_io(png_ptr, ofile);

	/* setting up png info header */
	png_set_IHDR(png_ptr, info_ptr, gfx->Width, gfx->Height, 8, PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);

	png_set_invert_alpha(png_ptr);
		
	/* let's flush the header down */
	png_write_info(png_ptr, info_ptr);

	/*
	#if __BYTE_ORDER = __LITTLE_ENDIAN
		png_set_swap(png_ptr);  // swap bytes to big endian, for little endian machines and only useful when writing 16 bits/channel;
	#endif
	*/

#if __BYTE_ORDER == __BIG_ENDIAN
        ptr = (unsigned char *)malloc(4*gfx->Width);
	for(h = 0; h < gfx->Height; h++) {
	  u = -1;
          for (z = 0; z < gfx->Width; z++) {
            p = gfx->Data[(size_t)h * (size_t)gfx->Width + (size_t)z];
            ptr[++u] = p&255;
            ptr[++u] = (p>>8)&255;     
            ptr[++u] = (p>>16)&255;
            ptr[++u] = 0;
          }  
          png_write_row(png_ptr, (void *) ptr);
	}
        free(ptr);
#else
	for(z = 0; z < gfx->Height; z++)
                png_write_row(png_ptr, (void *)(gfx->Data + (size_t)z * (size_t)gfx->Width));
#endif   

	png_write_end(png_ptr, NULL);

	png_destroy_write_struct(&png_ptr, &info_ptr);
	/* that's it */		

	return 0;
}

int GFX_Read_TARGA (FILE *ifile, unsigned char *check_header, struct GFX_DATA *gfx)
{
	unsigned char header[20];
	int *palette = NULL;
	int color_map_origin, color_map_length, image_type, pixel_depth;
	int x, y, value, packet, count, s;
	size_t pixels, z;
	int is_rle;

	gfx->Data = NULL;
	memcpy(header, check_header, 8);
	if(fread(header + 8, 1, 10, ifile) != 10) {
		fprintf(stderr, "cannot read Targa header (file corrupt?)\n");
		return GFX_ERROR_READ_ERROR;
	}

	gfx->Width = (int)header[12] | ((int)header[13] << 8);
	gfx->Height = (int)header[14] | ((int)header[15] << 8);
	if(gfx->Width <= 0 || gfx->Height <= 0 ||
	   (size_t)gfx->Width > SIZE_MAX / (size_t)gfx->Height / sizeof(*gfx->Data))
		goto invalid_targa;
	pixels = (size_t)gfx->Width * (size_t)gfx->Height;
	image_type = header[2];
	pixel_depth = header[16];
	is_rle = image_type == 9 || image_type == 10 || image_type == 11;

	for(x = 0; x < header[0]; x++)
		if(getc(ifile) == EOF)
			goto invalid_targa;

	color_map_origin = (int)header[3] | ((int)header[4] << 8);
	color_map_length = (int)header[5] | ((int)header[6] << 8);
	if(header[1] > 1)
		goto unsupported_targa;
	if(header[1] == 1) {
		if(color_map_length <= 0 || color_map_origin + color_map_length > 256 ||
		   (header[7] != 16 && header[7] != 24 && header[7] != 32))
			goto unsupported_targa;
		palette = (int *)malloc(256 * sizeof(*palette));
		if(!palette)
			return GFX_ERROR_MEMORY_PROBLEM;
		for(x = color_map_origin; x < color_map_origin + color_map_length; x++)
			if(GFX_Read_TARGA_RGB(ifile, header[7], NULL, 0, 0, palette + x) < 0)
				goto invalid_targa;
	}

	if((image_type == 1 || image_type == 9) ?
	       (pixel_depth != 8 || !palette) :
	   (image_type == 3 || image_type == 11) ?
	       (pixel_depth != 8) :
	   (image_type == 2 || image_type == 10) ?
	       (pixel_depth != 16 && pixel_depth != 24 && pixel_depth != 32) : 1)
		goto unsupported_targa;

	gfx->Data = (int *)malloc(pixels * sizeof(*gfx->Data));
	if(!gfx->Data)
		goto memory_error_targa;

	if(!is_rle) {
		for(z = 0; z < pixels; z++) {
			if(GFX_Read_TARGA_RGB(ifile, pixel_depth, palette,
			                      color_map_origin, color_map_length, &value) < 0)
				goto invalid_targa;
			x = (int)(z % (size_t)gfx->Width);
			y = (int)(z / (size_t)gfx->Width);
			if(header[17] & 16)
				x = gfx->Width - 1 - x;
			if(!(header[17] & 32))
				y = gfx->Height - 1 - y;
			gfx->Data[(size_t)y * (size_t)gfx->Width + (size_t)x] = value;
		}
	} else {
		for(z = 0; z < pixels; ) {
			packet = getc(ifile);
			if(packet == EOF)
				goto invalid_targa;
			count = (packet & 127) + 1;
			if((size_t)count > pixels - z)
				goto invalid_targa;

			if(packet & 128) {
				if(GFX_Read_TARGA_RGB(ifile, pixel_depth, palette,
				                      color_map_origin, color_map_length, &value) < 0)
					goto invalid_targa;
				for(s = 0; s < count; s++, z++) {
					x = (int)(z % (size_t)gfx->Width);
					y = (int)(z / (size_t)gfx->Width);
					if(header[17] & 16)
						x = gfx->Width - 1 - x;
					if(!(header[17] & 32))
						y = gfx->Height - 1 - y;
					gfx->Data[(size_t)y * (size_t)gfx->Width + (size_t)x] = value;
				}
			} else {
				for(s = 0; s < count; s++, z++) {
					if(GFX_Read_TARGA_RGB(ifile, pixel_depth, palette,
					                      color_map_origin, color_map_length, &value) < 0)
						goto invalid_targa;
					x = (int)(z % (size_t)gfx->Width);
					y = (int)(z / (size_t)gfx->Width);
					if(header[17] & 16)
						x = gfx->Width - 1 - x;
					if(!(header[17] & 32))
						y = gfx->Height - 1 - y;
					gfx->Data[(size_t)y * (size_t)gfx->Width + (size_t)x] = value;
				}
			}
		}
	}

	free(palette);
	return 0;

unsupported_targa:
	free(palette);
	fprintf(stderr, "unsupported Targa data format %i@%i\n", header[2], header[16]);
	return GFX_ERROR_UNSUPP_FORMAT;

memory_error_targa:
	free(palette);
	fprintf(stderr, "error allocating memory for Targa image\n");
	return GFX_ERROR_MEMORY_PROBLEM;

invalid_targa:
	free(palette);
	free(gfx->Data);
	gfx->Data = NULL;
	fprintf(stderr, "invalid or truncated Targa image\n");
	return GFX_ERROR_READ_ERROR;
}


int GFX_Read_TARGA_RGB(FILE *ifile, int bits, int *palette,
                       int palette_origin, int palette_length, int *c)
{
	int first, second, red, green, blue;

	if(!ifile || !c)
		return -1;
	if(bits == 8) {
		first = getc(ifile);
		if(first == EOF)
			return -1;
		if(palette) {
			if(first < palette_origin || first >= palette_origin + palette_length)
				return -1;
			*c = palette[first];
		} else {
			*c = first * 65793;
		}
		return 0;
	}
	if(bits == 16) {
		first = getc(ifile);
		if(first == EOF)
			return -1;
		second = getc(ifile);
		if(second == EOF)
			return -1;
		red = (int)((255.0 / 31.0) * (float)((first & 124) / 4));
		green = (int)((255.0 / 31.0) * (float)(((first & 3) << 3) | ((second & 224) / 32)));
		blue = (int)((255.0 / 31.0) * (float)(second & 31));
#if __BYTE_ORDER == __BIG_ENDIAN	   
		*c = (red << 16) + (green << 8) + blue;
#else	   
		*c = red + (green << 8) + (blue << 16);
#endif	   
		return 0;
	}
	if(bits == 24 || bits == 32) {
		red = getc(ifile);
		if(red == EOF)
			return -1;
		green = getc(ifile);
		if(green == EOF)
			return -1;
		blue = getc(ifile);
		if(blue == EOF)
			return -1;
#if __BYTE_ORDER == __BIG_ENDIAN	   
		*c = (red << 16) + (green << 8) + blue;
#else	   
		*c = red + (green << 8) + (blue << 16);
#endif	   
		if(bits == 32 && getc(ifile) == EOF)
			return -1;
		return 0;
	}
	return -1;
}

/* writes all gfx data to stdout, preceded by the resolution of gfx data - everything 32 bit wide */
int GFX_Write_PPM (FILE *ofile, struct GFX_DATA *gfx)
{
	int a, x, y;

	fprintf(ofile, "P6\n");
	fprintf(ofile, "%i %i\n", gfx->Width, gfx->Height);
	fprintf(ofile, "255\n");
	a = 0;
	for(y = 0; (y < gfx->Height) && (a != EOF); y++)
		for(x = 0; (x < gfx->Width) && (a != EOF); x++)	{
			putc(gfx->Data[y * gfx->Width + x] & 255, ofile);
			putc((gfx->Data[y * gfx->Width + x] >> 8) & 255, ofile);
			a = putc((gfx->Data[y * gfx->Width + x] >> 16) & 255, ofile);
		}
	if(a != EOF) {
		return 0;
	} else {
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED;\n");
			fprintf(stderr, "cannot write to file! (disk full?)\n");
		return GFX_ERROR_WRITE_ERROR;
	}
}

int GFX_Write_TARGA (FILE *ofile, struct GFX_DATA *gfx)
{
	int a, x, y;
	/* standard TARGA header consists of 18 bytes */
	/* id tag length */
	putc(strlen("created by stereograph"), ofile);
	/* color pallette, yes/no */
	putc(0, ofile);
	/* TARGA type 2: RGB 24 bit, no pallette */
	putc(2, ofile);
	/* 5 following bytes contain only pallette information */
	putc(0, ofile);
	putc(0, ofile);
	putc(0, ofile);
	putc(0, ofile);
	putc(0, ofile);
	/* x offset */
	putc(0, ofile);
	putc(0, ofile);
	/* y offset */
	putc(0, ofile);
	putc(0, ofile);
	/* width, low byte first */
	putc(gfx->Width & 255, ofile);
	putc((gfx->Width >> 8) & 255, ofile);
	/* height */
	putc(gfx->Height & 255, ofile);
	putc((gfx->Height >> 8) & 255, ofile);
	/* bits per pixel */
	putc(32-8, ofile);
	/* Image Descriptor Flags */
	putc(0, ofile);
	fwrite("created by stereograph", sizeof(char), strlen("created by stereograph"), ofile);
	/* data follows */
	a = 0;
	for(y = gfx->Height - 1; (y >= 0) && (a != EOF); y--)
		for(x = 0; (x < gfx->Width) && (a != EOF); x++)	{
#if __BYTE_ORDER == __BIG_ENDIAN		   
			putc((gfx->Data[y * gfx->Width + x] >>16) & 255, ofile);
			putc((gfx->Data[y * gfx->Width + x] >> 8) & 255, ofile);
			a = putc(gfx->Data[y * gfx->Width + x] & 255, ofile);
#else		   
			putc(gfx->Data[y * gfx->Width + x] & 255, ofile);
			putc((gfx->Data[y * gfx->Width + x] >> 8) & 255, ofile);
			a = putc((gfx->Data[y * gfx->Width + x] >> 16) & 255, ofile);
#endif		   
		}
	if(a != EOF) {
		return 0;
	} else {
		if(stereograph_verbose) printf("FAILED;\n"); else fprintf(stderr, "writing gfx data...FAILED;\n");
			fprintf(stderr, "cannot write to file! (disk full?)\n");
		return GFX_ERROR_WRITE_ERROR;
	}
}


int fdata_to_GFX(float *datafield[5], struct GFX_DATA *gfx) {
	size_t z, pixels;
	float a, b;
	if(!gfx || gfx->Width <= 0 || gfx->Height <= 0 ||
	   (size_t)gfx->Width > SIZE_MAX / (size_t)gfx->Height)
		return GFX_ERROR_MEMORY_PROBLEM;
	pixels = (size_t)gfx->Width * (size_t)gfx->Height;
	a = frand1();
	b = sqrt(a * frand1());
	for(z = 0; z < pixels; z++) {
		if(datafield[3][z] > a) {
			gfx->Data[z] = (int)(datafield[2][z] * (rand()&255));
			gfx->Data[z] += (int)(datafield[0][z] * (rand()&255)) << 8;
			gfx->Data[z] += (int)(datafield[1][z] * (rand()&255)) << 16;
		} else if (datafield[3][z] > b) {
			gfx->Data[z] = (int)(datafield[0][z] * 255.0);
			gfx->Data[z] += (int)(datafield[1][z] * 255.0) << 8;
			gfx->Data[z] += (int)(datafield[2][z] * 255.0) << 16;
		} else {
			gfx->Data[z] = (int)(datafield[0][z] * datafield[4][z] * 255.0);
			gfx->Data[z] += (int)(datafield[1][z] * datafield[4][z] * 255.0) << 8;
			gfx->Data[z] += (int)(datafield[2][z]  * datafield[4][z] * 255.0) << 16;
			gfx->Data[z] += (int)(datafield[1][z] * (1.0 - datafield[4][z]) * 255.0);
			gfx->Data[z] += (int)(datafield[2][z] * (1.0 - datafield[4][z]) * 255.0) << 8;
			gfx->Data[z] += (int)(datafield[0][z]  * (1.0 - datafield[4][z]) * 255.0) << 16;
		}
	}
	return 0;
}


float c_sin(int a, float b) {
	static float *sincache = NULL;
	static float cached_b = 0.0f;
	static size_t cache_capacity = 0;
	static int cache_warning_shown = 0;
	size_t required;

	if(!isfinite(b) || b <= 0.0f) {
		free(sincache);
		sincache = NULL;
		cached_b = 0.0f;
		cache_capacity = 0;
		return 0.0f;
	}

	if(a < 0 || (float)a >= b)
		return sin(PI * (1.5 + ((float)a / b)));
	if((long double)b > (long double)SIZE_MAX / sizeof(*sincache))
		return sin(PI * (1.5 + ((float)a / b)));

	required = (size_t)ceilf(b);
	if(required > cache_capacity) {
		float *new_sincache = (float *)realloc(sincache, required * sizeof(*sincache));
		if(!new_sincache) {
			if(!cache_warning_shown) {
				fprintf(stderr, "cannot allocate sine cache; computing values directly\n");
				cache_warning_shown = 1;
			}
			return sin(PI * (1.5 + ((float)a / b)));
		}
		sincache = new_sincache;
		cache_capacity = required;
	}

	if(cached_b != b) {
		size_t i;
		for(i = 0; i < required; i++)
			sincache[i] = sin(PI * (1.5 + ((float)i / b)));
		cached_b = b;
		cache_warning_shown = 0;
	}

	if(!sincache)
		return sin(PI * (1.5 + ((float)a / b)));

	return sincache[a];
}


void Sinline_Fill_H(float *dataline, int x1, int x2, int image_width) {
	static int z;
	static float a;

	a = 0.5 * (dataline[x1] - dataline[x2 % image_width]);
	for(z = x1 + 1; z < x2; z++)
		//dataline[z % image_width] = dataline[x1] - (a * (sin(PI * (1.5 + ((float)(z - x1) / (float)(x2 - x1)))) + 1.0));
		dataline[z % image_width] = dataline[x1] - (a * (c_sin(z - x1, (float)(x2 - x1)) + 1.0));
}


void Sinline_Fill_H_flat(float *dataline, int x1, int x2, int image_width) {
	static int z;
	static float a;

	a = 0.5 * (dataline[x1] - dataline[x2 % image_width]);
	for(z = x1 + 1; z < x2; z++)
		dataline[z % image_width] = dataline[x1] - a;
}


void Sinline_Fill_datafield_H(float* datafield, int image_width, int image_height) {
	int tx, x, y;
	int lines, line_offset;
	float phase;
	float period;
	//float a;

	lines = 1 + (5*image_width/image_height) + rand() % 4;
	line_offset = (int)((float)image_width * frand1()) / lines;
	for(tx = 0; tx < lines; tx++) {
		//period = PI / (float)image_height / (((a = frand1()) == 0) ? 1.0 : a);    // to avoid division by zero
		period = (PI / (float)image_height) / (frand1()*0.5 + 0.1);
		phase = frand1() * 2.0 * PI;
		x = line_offset + ((image_width / lines) * tx);
		for(y = 0; y < image_height; y++) {
				datafield[(size_t)y * (size_t)image_width + (size_t)x] = 0.5 + (0.5 * sin(phase + period * (float)y));
			if(tx > 0)
					Sinline_Fill_H(datafield + (size_t)y * (size_t)image_width, x - (image_width/lines), x, image_width);
		}
	}
	for(y = 0; y < image_height; y++)
			Sinline_Fill_H(datafield + (size_t)y * (size_t)image_width, line_offset + ((image_width / lines) * (lines - 1)), line_offset + image_width, image_width);
}


void Sinline_Fill_V(float *dataline, int y1, int y2, int image_height, int image_width) {
	static int z;
	static float a;

	a = 0.5 * (dataline[(size_t)y1 * (size_t)image_width] -
	           dataline[(size_t)(y2 % image_height) * (size_t)image_width]);
	for(z = y1 + 1; z < y2; z++)
		//dataline[(z % image_height) * image_width] = dataline[y1*image_width] - (a * (sin(PI * (1.5 + ((float)(z - y1) / (float)(y2 - y1)))) + 1.0));
		dataline[(size_t)(z % image_height) * (size_t)image_width] =
			dataline[(size_t)y1 * (size_t)image_width] -
			(a * (c_sin(z - y1, (float)(y2 - y1)) + 1.0));
}


void Sinline_Fill_V_flat(float *dataline, int y1, int y2, int image_height, int image_width) {
	static int z;
	static float a;

	a = 0.5 * (dataline[(size_t)y1 * (size_t)image_width] -
	           dataline[(size_t)(y2 % image_height) * (size_t)image_width]);
	for(z = y1 + 1; z < y2; z++)
		dataline[(size_t)(z % image_height) * (size_t)image_width] =
			dataline[(size_t)y1 * (size_t)image_width] - a;
}


void Sinline_Fill_datafield_V(float* datafield, int image_width, int image_height) {
	int ty, x, y;
	int lines, line_offset;
	float phase;
	float period;

	lines = 1 + (3*image_height/image_width) + rand() % 4;
	line_offset = (int)((float)image_height * frand1()) / lines;
	for(ty = 0; ty < lines; ty++) {
		period = 2.0*(PI / (float)image_width) * (rand()%4 + 1);    // to avoid division by zero
		phase = frand1() * 2.0 * PI;
		y = line_offset + ((image_height / lines) * ty);
		for(x = 0; x < image_width; x++) {
			datafield[(size_t)y * (size_t)image_width + (size_t)x] = 0.5 + (0.5 * sin(phase + period * (float)x));
			if(ty > 0)
				Sinline_Fill_V(datafield + x, y - (image_height/lines), y, image_height, image_width);
		}
	}
	for(x = 0; x < image_width; x++)
		Sinline_Fill_V(datafield + x, line_offset + ((image_height / lines) * (lines - 1)), line_offset + image_height, image_height, image_width);
}


void Sinline_merge_datafields_add(float *datafield, float *datafield1, float *datafield2, int c) {
	int z;
	for(z = 0; z < c; z++)
		datafield[z] = 0.5 * (datafield1[z] + datafield2[z]);
}


void Sinline_merge_datafields_mul(float *datafield, float *datafield1, float *datafield2, int c) {
	int z;
	for(z = 0; z < c; z++)
		datafield[z] = sqrt(datafield1[z] * datafield2[z]);
}


int GFX_Generate_SinlineTexture(struct GFX_DATA *gfx)
{
	int z, pixel_count;
	size_t pixels;
	float *a = NULL, *datafield[5];

	if(!gfx || gfx->Width <= 0 || gfx->Height <= 0 ||
	   (size_t)gfx->Width > SIZE_MAX / (size_t)gfx->Height / sizeof(*datafield[0]))
		return GFX_ERROR_MEMORY_PROBLEM;
	pixels = (size_t)gfx->Width * (size_t)gfx->Height;
	if(pixels > INT_MAX)
		return GFX_ERROR_MEMORY_PROBLEM;
	pixel_count = (int)pixels;

	for(z = 0; z < 5; z++)
		datafield[z] = NULL;
	for(z = 0; z < 5; z++) {
		a = datafield[z] = (float*)malloc(pixels * sizeof(*datafield[z]));
		if(!a)
			break;
	}
	if(a) {

			Sinline_Fill_datafield_H(datafield[0], gfx->Width, gfx->Height);
			Sinline_Fill_datafield_V(datafield[1], gfx->Width, gfx->Height);
			Sinline_merge_datafields_add(datafield[2], datafield[0], datafield[1], pixel_count);
			Sinline_Fill_datafield_H(datafield[0], gfx->Width, gfx->Height);
			Sinline_Fill_datafield_V(datafield[1], gfx->Width, gfx->Height);
			Sinline_merge_datafields_mul(datafield[2], datafield[2], datafield[1], pixel_count);
			Sinline_merge_datafields_add(datafield[2], datafield[2], datafield[0], pixel_count);

			Sinline_Fill_datafield_H(datafield[0], gfx->Width, gfx->Height);
			Sinline_Fill_datafield_V(datafield[1], gfx->Width, gfx->Height);
			Sinline_merge_datafields_mul(datafield[3], datafield[0], datafield[1], pixel_count);
			Sinline_Fill_datafield_H(datafield[0], gfx->Width, gfx->Height);
			Sinline_Fill_datafield_V(datafield[1], gfx->Width, gfx->Height);
			Sinline_merge_datafields_add(datafield[3], datafield[3], datafield[0], pixel_count);
			Sinline_merge_datafields_add(datafield[3], datafield[3], datafield[1], pixel_count);

			Sinline_Fill_datafield_H(datafield[0], gfx->Width, gfx->Height);
			Sinline_Fill_datafield_V(datafield[1], gfx->Width, gfx->Height);
			Sinline_merge_datafields_mul(datafield[1], datafield[0], datafield[1], pixel_count);
			Sinline_Fill_datafield_H(datafield[0], gfx->Width, gfx->Height);
			Sinline_merge_datafields_add(datafield[1], datafield[0], datafield[1], pixel_count);
			Sinline_Fill_datafield_V(datafield[0], gfx->Width, gfx->Height);
			Sinline_merge_datafields_add(datafield[1], datafield[0], datafield[1], pixel_count);

			Sinline_Fill_datafield_H(datafield[4], gfx->Width, gfx->Height);
			Sinline_Fill_datafield_V(datafield[1], gfx->Width, gfx->Height);
			Sinline_merge_datafields_mul(datafield[1], datafield[4], datafield[1], pixel_count);
			Sinline_Fill_datafield_H(datafield[4], gfx->Width, gfx->Height);
			Sinline_merge_datafields_add(datafield[1], datafield[4], datafield[1], pixel_count);
			Sinline_Fill_datafield_V(datafield[4], gfx->Width, gfx->Height);
			Sinline_merge_datafields_add(datafield[1], datafield[4], datafield[1], pixel_count);

			for(z = 0; z < 4; z++) {
				Sinline_Fill_datafield_H(datafield[4], gfx->Width, gfx->Height);
				Sinline_merge_datafields_add(datafield[z], datafield[4], datafield[z], pixel_count);
				Sinline_Fill_datafield_V(datafield[4], gfx->Width, gfx->Height);
				Sinline_merge_datafields_add(datafield[z], datafield[4], datafield[z], pixel_count);
			}
			Sinline_Fill_datafield_V(datafield[4], gfx->Width, gfx->Height);

		c_sin(0, 0);
		fdata_to_GFX(datafield, gfx);
		for(z = 0; z < 5; z++)
			free(datafield[z]);
	} else {
		for(z = 0; (z < 5) && datafield[z]; z++)
			free(datafield[z]);
		free(gfx->Data);
		gfx->Data = NULL;
		if (stereograph_verbose) printf("FAILED\n");
		fprintf(stderr, "could not allocate memory;\n");
		return GFX_ERROR_MEMORY_PROBLEM;
	}

	return 0;
}

#ifdef X11GUI

static Bool evpred(Display *display, XEvent *event, XPointer argument)
{
        (void)display;
        (void)event;
        (void)argument;
        return (True);
}

static void launch_xpaint(void)
{
    pid_t launcher = fork();

    if (launcher == 0) {
        pid_t cleanup = fork();
        pid_t editor;
        char *arguments[] = {"xpaint", "stereo.png", NULL};

        if (cleanup < 0)
            _exit(127);
        if (cleanup > 0)
            _exit(0);

        int result = posix_spawnp(&editor, arguments[0], NULL, NULL, arguments, environ);
        if (result != 0) {
            errno = result;
            perror(arguments[0]);
            unlink("stereo.png");
            _exit(127);
        }
        while (waitpid(editor, NULL, 0) < 0 && errno == EINTR)
            ;
        unlink("stereo.png");
        _exit(0);
    }
    if (launcher < 0) {
        perror("fork");
        return;
    }
    while (waitpid(launcher, NULL, 0) < 0 && errno == EINTR)
        ;
}

int GFX_Write_X11 (FILE * ofile, struct GFX_DATA *gfx)
{
	(void)ofile;

        static char *gfx_msg[GFX_IO_C+1] = {
	   "Hide menu",
	   "Save as .jpg",
	   "Save as .png",	     
	   "Save as .ppm",
	   "Save as .tga",
	   "Edit in xpaint"
	};
        char name[256];
	Display *dpy;
        Window root, win = None;
        XImage * image = NULL;
        Pixmap pixmap = None;
        Visual * visual;
        Colormap cmap = None;
        GC gc = NULL;
        int scr;
        int bigendian;
        int p, x, y, z, t;
        int depth, color_pad;
        int do_print = 0;
        int i, j;
        unsigned char *ind = NULL;
        unsigned char r, g, b;
        Pixel black, white;
        XGCValues gcv;
        XFontStruct *font = NULL;
        XEvent ev;
        XColor xc;
        Atom wm_delete_window, wm_protocols;
        KeySym keysym;
        char                    buffer[1];

	dpy = XOpenDisplay(NULL);
        if (dpy == (Display *)NULL) {
                fprintf(stderr, "X11: can't open display\n");
                exit(-1);
        }
        bigendian = (ImageByteOrder(dpy) == MSBFirst);
        scr = DefaultScreen(dpy);
        visual = DefaultVisual(dpy, scr);
        root = RootWindow(dpy, scr);

        black = BlackPixel(dpy, scr);
        white = WhitePixel(dpy, scr);
        font = XLoadQueryFont(dpy, "7x13");
        if (!font)
            goto memory_error;
   
	gcv.background = black;
	gcv.foreground = white;
        gc = XCreateGC(dpy, root, GCForeground | GCBackground, &gcv);
        if (!gc)
            goto memory_error;
        XSetFont(dpy, gc, font->fid);

        depth = DefaultDepth(dpy, scr);
        if (depth > 16)
            color_pad = 32;
        else if (depth > 8)
            color_pad = 16;
        else
            color_pad = 8;
        
        wm_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
        wm_delete_window = XInternAtom(dpy, "WM_DELETE_WINDOW", False);

        win = XCreateSimpleWindow(dpy, root,
			    50, 50, gfx->Width, gfx->Height, 0,
		            white, black);
        if (win == None)
            goto memory_error;
        pixmap = XCreatePixmap(dpy, root, gfx->Width, gfx->Height, depth);
        if (pixmap == None)
            goto memory_error;
        image = XCreateImage(dpy, visual, depth,
                    ZPixmap, 0, NULL, 
                    gfx->Width, gfx->Height, color_pad, 0);
        if (!image || gfx->Height <= 0 || image->bytes_per_line <= 0 ||
            (size_t)gfx->Height > SIZE_MAX / (size_t)image->bytes_per_line)
            goto memory_error;
        z = 0;
        image->data = malloc((size_t)gfx->Height * (size_t)image->bytes_per_line);
        if (!image->data)
            goto memory_error;
   
        if (depth<=8) {
            cmap = XCreateColormap(dpy, root, visual, AllocNone);
            if (cmap == None)
                goto memory_error;
	    ind = (unsigned char *) malloc(252);
            if (!ind)
                goto memory_error;
            xc.flags = DoRed | DoGreen | DoBlue;
	    for (b = 0; b < 6; b++)
	    for (g = 0; g < 7; g++)
	    for (r = 0; r < 6; r++) {
	        x = b*42 + g*6 + r;
	        xc.red = (r*51)<<8;
	        xc.green = (g*42+g/2)<<8;
	        xc.blue = (b*51)<<8;
	        XAllocColor(dpy, cmap, &xc);
	        ind[x] = xc.pixel;
	    }
	    black = ind[0];
	    white = ind[251];
	    XSetWindowColormap(dpy, win, cmap);
	}

        if (depth == 16 && visual->green_mask==992) depth = 15;
        if (depth > 16)
        for (y = 0; y < gfx->Height; y++)
	  for (x = 0; x < gfx->Width; x++) {
	      p = gfx->Data[z];
              t = y * image->bytes_per_line + x * 4;
              if (bigendian) {
                image->data[t+1] = p&255;	     
                image->data[t+2] = (p>>8)&255;
                image->data[t+3] = (p>>16)&255;
	      } else {
              image->data[t] = (p>>16)&255;
              image->data[t+1] = (p>>8)&255;
              image->data[t+2] = p&255;
	      }
              z++;
	  }
        if (depth == 16)
        for (y = 0; y < gfx->Height; y++)
	  for (x = 0; x < gfx->Width; x++) {
	      p = gfx->Data[z];
              t = y * image->bytes_per_line + x * 2;
	      r = p&255;
	      g = (p>>8)&255;
	      b = (p>>16)&255;
              if (bigendian) {	     
                image->data[t+1] = (b&248)>>3 | (g&28)<<3;
                image->data[t] = (g&224)>>5 | (r&248);
	      } else {
                image->data[t] = (b&248)>>3 | (g&28)<<3;
                image->data[t+1] = (g&224)>>5 | (r&248);
	      }
              z++;
	  }
        if (depth == 15)
        for (y = 0; y < gfx->Height; y++)
	  for (x = 0; x < gfx->Width; x++) {
	      p = gfx->Data[z];
              t = y * image->bytes_per_line + x * 2;
	      r = p&255;
	      g = (p>>8)&255;
	      b = (p>>16)&255;
              if (bigendian) {
                image->data[t+1] = (b&248)>>3 | (g&56)<<2;
                image->data[t] = (g&192)>>6 | (r&248)>>1;
	      } else {
                image->data[t] = (b&248)>>3 | (g&56)<<2;
                image->data[t+1] = (g&192)>>6 | (r&248)>>1;
	      }
              z++;
	  }
        if (depth <= 8)
        for (y = 0; y < gfx->Height; y++)
	  for (x = 0; x < gfx->Width; x++) {
	      p = gfx->Data[z];
              t = y * image->bytes_per_line + x;
	      r = p&255;
	      g = (p>>8)&255;
	      b = (p>>16)&255;
              image->data[t] = ind[((b+24)/51)*42+((2*g+41)/85)*6+(r+24)/51];
              z++;
	  }
        XStoreName(dpy, win, "Stereograph");
	XSetWMProtocols(dpy, win, &wm_delete_window, 1);
        XSelectInput(dpy, win, ButtonPressMask | ButtonReleaseMask |
		               KeyReleaseMask | ExposureMask);
        XPutImage(dpy, pixmap, gc, image, 0, 0, 0, 0, gfx->Width, gfx->Height);
        XDestroyImage(image);
        XSetWindowBackgroundPixmap(dpy, win, pixmap);
        XMapRaised(dpy, win);
	XFlush(dpy);

        for (;;) {
	    if (XCheckIfEvent(dpy, &ev, evpred, (XPointer)0)) {
                if (ev.type == ClientMessage &&
                    ev.xclient.message_type == wm_protocols &&
                    ev.xclient.format == 32 &&
                    ev.xclient.data.l[0] == (long)wm_delete_window) {
		finish:
		    XDestroyWindow(dpy, win);
		    XFreePixmap(dpy, pixmap);
                    XCloseDisplay(dpy);
	            exit(0);
		}
                if (ev.type == ButtonPress) {
		    if (!do_print) do_print = 1;
		    else do_print = 2;
		}
		if (ev.type == ButtonRelease && do_print) {
		    if (do_print == 1) 
		        do_print = 2;
		    else {
		        j = -1;
		        for (i=0; i<=GFX_IO_C; i++)
			    if (ev.xbutton.x>10 && ev.xbutton.x<130 &&
			        ev.xbutton.y>30*i+10 && ev.xbutton.y<30*i+30)
			        j = i;
		        if (j == 0) do_print = 0;
		        else
			if (j>0 && j<GFX_IO_C) {
			    snprintf(name, sizeof(name), "Saving into : stereo%s", gfx_msg[j]+8);
		            XSetForeground(dpy, gc, black);
		            XFillRectangle(dpy, win, gc, 0, 
					   gfx->Height-30, 190, 30);
		            XSetForeground(dpy, gc, white);
			    XDrawString(dpy, win, gc, 10, gfx->Height-10,
					name, strlen(name));
			    XFlush(dpy);
			    GFX_Write_File(name+14, j, gfx);			   
		        }
			if (j==GFX_IO_C) {
			    if (!GFX_Write_File("stereo.png", GFX_IO_PNG, gfx))
			        launch_xpaint();
			}
		        if (do_print) continue;			   
		    }
		}
		if (ev.type == KeyRelease) {
                    XLookupString((XKeyEvent *) &ev, buffer, 1, &keysym, NULL);
		    if (keysym == XK_p || keysym == XK_P)
		        do_print = 1;
		    if (keysym == XK_q || keysym == XK_Q ||
                        keysym == XK_Escape) goto finish;
		}
	        if (do_print) {
		   XSetForeground(dpy, gc, black);
		   XFillRectangle(dpy, win, gc, 0, 0, 140, 190);
		   XSetForeground(dpy, gc, white);				  
		   for (i=0; i<=GFX_IO_C; i++) {
		       XDrawRectangle(dpy, win, gc, 10, 30*i+10, 120, 20);
		       XDrawString(dpy, win, gc, 20, 30*i+24,
				   gfx_msg[i], strlen(gfx_msg[i]));
		   }
		   
		} else
		   XClearWindow(dpy, win);
	   } else
	     usleep(50000);
	}
        exit(-1);

memory_error:
        fprintf(stderr, "cannot allocate X11 image resources\n");
        free(ind);
        if (image)
            XDestroyImage(image);
        if (cmap != None)
            XFreeColormap(dpy, cmap);
        if (pixmap != None)
            XFreePixmap(dpy, pixmap);
        if (win != None)
            XDestroyWindow(dpy, win);
        if (gc)
            XFreeGC(dpy, gc);
        if (font)
            XFreeFont(dpy, font);
        XCloseDisplay(dpy);
        return GFX_ERROR_MEMORY_PROBLEM;
}

#endif /* X11GUI */
