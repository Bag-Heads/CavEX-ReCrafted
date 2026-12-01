/* Soak-only streaming waypoint reader. No entity/terrain/physics dependencies.
 * Text companion is produced only after plan_soak_route's terrain proof gates.
 * One point per block retains every checked corner; the Wii holds two points.
 */
#ifndef GAME_SOAK_WAYPOINT_H
#define GAME_SOAK_WAYPOINT_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <errno.h>
#include <ctype.h>

struct soak_waypoint {
	FILE* file;
	int x, y, z, dimension;
	int origin_x, origin_y, origin_z;
	unsigned count, index, seconds, recoveries, loop_start_index;
	long points_offset, loop_offset;
	uint32_t started_ms, progress_ms, real_progress_ms;
	float best_distance;
	double max_radius, pace_radius;
	bool started, failed, ended, loop;
	const char* error;
};

static inline void soak_waypoint_close(struct soak_waypoint* s) {
	if(s->file) fclose(s->file);
	s->file = NULL;
}

static inline bool soak_waypoint_fail(struct soak_waypoint* s, const char* error) {
	s->failed = true; s->error = error;
	soak_waypoint_close(s);
	return false;
}

static inline bool soak_waypoint_token(FILE* file, char* out, size_t capacity) {
	int c;
	do { c=fgetc(file); } while(c != EOF && isspace((unsigned char)c));
	if(c == EOF) return false;
	size_t used=0;
	do {
		if(c < 33 || c > 126 || used+1 >= capacity) return false;
		out[used++]=(char)c;
		c=fgetc(file);
	} while(c != EOF && !isspace((unsigned char)c));
	out[used]=0;
	return true;
}

static inline bool soak_waypoint_integer(FILE* file, int64_t low, int64_t high,
	int64_t* out) {
	char token[32], *end;
	if(!soak_waypoint_token(file,token,sizeof(token)) || ferror(file)) return false;
	errno=0;
	long long value=strtoll(token,&end,10);
	if(errno || *end || end == token || value < low || value > high) return false;
	*out=(int64_t)value;
	return true;
}

static inline bool soak_waypoint_read(struct soak_waypoint* s) {
	int64_t vx,vy,vz;
	if(!s->file || !soak_waypoint_integer(s->file,-30000000,30000000,&vx)
	   || !soak_waypoint_integer(s->file,1,124,&vy)
	   || !soak_waypoint_integer(s->file,-30000000,30000000,&vz))
		return soak_waypoint_fail(s, "invalid_or_missing_waypoint_coordinate");
	int x=(int)vx,y=(int)vy,z=(int)vz;
	if(s->index && (abs(x-s->x)+abs(z-s->z) != 1 || y-s->y > 1 || y-s->y < -3))
		return soak_waypoint_fail(s, "invalid_waypoint_edge");
	if(!s->index) { s->origin_x = x; s->origin_y = y; s->origin_z = z; }
	/* Promote BEFORE subtracting/squaring: world coordinates are signed and
	 * their radius squared need not fit int32. Radius is local to this route's
	 * own dimension; Nether coordinates are never multiplied by eight here. */
	double radius = hypot((double)x - (double)s->origin_x,
		(double)z - (double)s->origin_z);
	if(radius > s->pace_radius) s->pace_radius = radius;
	s->x = x; s->y = y; s->z = z;
	s->index++;
	s->best_distance = 1.0e9F;
	return true;
}

static inline bool soak_waypoint_open(struct soak_waypoint* s, const char* path,
	const char* build, int64_t seed, unsigned player, int dimension, unsigned seconds) {
	memset(s, 0, sizeof(*s));
	/* Route companions use explicit ASCII LF. Binary mode keeps ftell/fseek
	 * offsets physical on Windows too; the parser accepts LF and CRLF. */
	s->file = fopen(path, "rb");
	if(!s->file) return soak_waypoint_fail(s, "route_file_missing");
	if(fseek(s->file,0,SEEK_END)) return soak_waypoint_fail(s,"route_seek_failed");
	long total_bytes=ftell(s->file);
	if(total_bytes < 0 || total_bytes > 6400256L || fseek(s->file,0,SEEK_SET))
		return soak_waypoint_fail(s,"route_size_or_seek");
	char magic[24], actual_build[96];
	int64_t version,actor,actual_seed,dim,duration,count;
	if(!soak_waypoint_token(s->file,magic,sizeof(magic))
	   || !soak_waypoint_integer(s->file,1,1,&version)
	   || !soak_waypoint_token(s->file,actual_build,sizeof(actual_build))
	   || !soak_waypoint_integer(s->file,INT64_MIN,INT64_MAX,&actual_seed)
	   || !soak_waypoint_integer(s->file,0,1,&actor)
	   || !soak_waypoint_integer(s->file,-1,0,&dim)
	   || !soak_waypoint_integer(s->file,660,10800,&duration)
	   || !soak_waypoint_integer(s->file,2,100000,&count)
	   || strcmp(magic, "CWSOAK_ROUTE") || version != 1 || strcmp(build, actual_build)
	   || actual_seed != seed || actor != player || dimension != dim || seconds != duration)
		return soak_waypoint_fail(s, "route_identity_mismatch");
	s->dimension=(int)dim;s->seconds=(unsigned)duration;s->count=(unsigned)count;
	long points_offset = ftell(s->file);
	if(points_offset < 0 || fseek(s->file, 0, SEEK_END))
		return soak_waypoint_fail(s, "route_seek_failed");
	s->points_offset = points_offset;
	long bytes = ftell(s->file);
	if(bytes < 0 || bytes > (long)s->count*64L+256L
	   || fseek(s->file, points_offset, SEEK_SET))
		return soak_waypoint_fail(s, "route_size_or_seek");
	for(unsigned i = 0; i < s->count; i++)
		if(!soak_waypoint_read(s)) return false;
	/* A closed Nether route explicitly opts into continuous walking for the
	 * timed soak. Other routes keep their radial high-water pacing. */
	s->loop = dimension == -1 && s->x == s->origin_x
		&& s->y == s->origin_y && s->z == s->origin_z;
	s->max_radius = s->pace_radius;
	if(!isfinite(s->max_radius) || s->max_radius <= 0)
		return soak_waypoint_fail(s, "route_zero_or_invalid_radius");
	int extra;
	do { extra=fgetc(s->file); } while(extra != EOF && isspace((unsigned char)extra));
	if(ferror(s->file)) return soak_waypoint_fail(s,"route_read_error");
	if(extra != EOF) {
		char marker[24];
		int64_t anchor;
		if(ungetc(extra,s->file) == EOF || dimension != -1
		   || !soak_waypoint_token(s->file,marker,sizeof marker)
		   || strcmp(marker,"LOOP_START") || s->count < 4
		   || !soak_waypoint_integer(s->file,1,s->count-3,&anchor))
			return soak_waypoint_fail(s,"invalid_loop_start");
		do { extra=fgetc(s->file); } while(extra != EOF && isspace((unsigned char)extra));
		if(ferror(s->file) || extra != EOF)
			return soak_waypoint_fail(s,"extra_waypoint_data");
		if(fseek(s->file,points_offset,SEEK_SET))
			return soak_waypoint_fail(s,"route_seek_failed");
		int64_t ax=0,ay=0,az=0;
		for(unsigned i=0; i<=(unsigned)anchor; i++) {
			if(!soak_waypoint_integer(s->file,-30000000,30000000,&ax)
			   || !soak_waypoint_integer(s->file,1,124,&ay)
			   || !soak_waypoint_integer(s->file,-30000000,30000000,&az))
				return soak_waypoint_fail(s,"invalid_loop_start");
		}
		s->loop_offset=ftell(s->file);
		if(s->loop_offset < 0 || s->x != ax || s->y != ay || s->z != az)
			return soak_waypoint_fail(s,"invalid_loop_start");
		s->loop_start_index=(unsigned)anchor;
		s->loop=true;
	}
	if(fseek(s->file, points_offset, SEEK_SET))
		return soak_waypoint_fail(s, "route_seek_failed");
	/* Validation must not carry its final prefix high-water into playback. */
	s->index = 0; s->pace_radius = 0;
	return soak_waypoint_read(s);
}

/* Real time, not physics tick count: loading/TPS stalls stay observable. The
 * caller supplies live collision/hazard checks and ordinary movement buttons.
 * No relocation: starting at a different generated spawn refuses the route.
 */
static inline bool soak_waypoint_target(struct soak_waypoint* s, int dimension,
	float x, float feet_y, float z, uint32_t now, bool grounded,
	float* yaw, bool* forward, bool* jump, bool* sneak, bool* recover) {
	*forward = *jump = *sneak = *recover = false;
	if(s->failed || s->ended) return false;
	if(dimension != s->dimension)
		return soak_waypoint_fail(s,"route_dimension_mismatch");
	float dx = s->x+0.5F-x, dz = s->z+0.5F-z;
	float distance = sqrtf(dx*dx+dz*dz);
	if(!s->started) {
		if(distance > 0.75F || fabsf(feet_y-s->y) > 0.5F)
			return soak_waypoint_fail(s, "route_start_mismatch");
		s->started = true; s->started_ms = s->progress_ms = now;
		s->real_progress_ms = now;
	}
	if(now-s->real_progress_ms > 60000u)
		return soak_waypoint_fail(s, "waypoint_stall_over60s");
	if(distance < 0.12F && grounded && fabsf(feet_y-s->y) < 0.3F) {
		if(s->loop && now-s->started_ms >= s->seconds*1000u) {
			s->ended = true; soak_waypoint_close(s); return false;
		}
		if(s->index == s->count) {
			if(!s->loop) {
				if(now-s->started_ms+2000u < s->seconds*1000u)
					return soak_waypoint_fail(s, "route_exhausted_early");
				s->ended = true; soak_waypoint_close(s); return false;
			}
			if(fseek(s->file, s->loop_start_index ? s->loop_offset : s->points_offset, SEEK_SET))
				return soak_waypoint_fail(s, "route_seek_failed");
			if(s->loop_start_index)
				s->index = s->loop_start_index+1;
			else {
				s->index = 0;
				s->pace_radius = 0;
			}
		}
		/* Detours must not delay outward progress as uniform edge-index pacing
		 * does. Pace the monotone radial high-water of the checked route prefix
		 * against its preflight maximum. Cross multiplication avoids division;
		 * straight cardinal routes retain the old integer deadline comparison.
		 * This only withholds ordinary forward input at grounded arrivals. */
		if(!s->loop && (double)(now-s->started_ms)*s->max_radius
		   < s->pace_radius*(double)s->seconds*1000.0) return true;
		if(!soak_waypoint_read(s)) return false;
		dx = s->x+0.5F-x; dz = s->z+0.5F-z;
		distance = sqrtf(dx*dx+dz*dz);
		s->progress_ms = now;
	}
	if(distance+0.1F < s->best_distance) {
		s->best_distance = distance; s->progress_ms = s->real_progress_ms = now;
	}
	if(now-s->progress_ms >= 8000u) {
		s->progress_ms = now;
		*recover = true;
		if(++s->recoveries > s->seconds*6u/1800u)
			return soak_waypoint_fail(s, "too_many_local_replans");
	}
	*yaw = atan2f(dx, dz);
	*forward = distance >= 0.12F;
	*jump = *forward && s->y > feet_y+0.1F;
	/* Beta Entity.moveEntity:276-297 holds grounded sneak on the upper ledge.
	 * A checked descent must leave it before airborne braking can apply. */
	*sneak = s->y < feet_y-0.1F ? !grounded : distance < 0.25F;
	return true;
}
#endif
