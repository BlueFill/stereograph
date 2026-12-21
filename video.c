/* FFmpeg-backed video input and output. */

#include <errno.h>
#include <spawn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "renderer.h"
#include "gfxio.h"
#include "stereograph.h"
#include "globals.h"

extern char **environ;

static int has_video_extension(const char *path)
{
	const char *extension;
	static const char *extensions[] = {
		"avi", "flv", "m2ts", "m4v", "mkv", "mov", "mp4", "mpeg",
		"mpg", "mts", "ogv", "ts", "webm", "wmv"
	};
	size_t i;

	if(!path)
		return 0;
	extension = strrchr(path, '.');
	if(!extension || !extension[1])
		return 0;
	extension++;
	for(i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++)
		if(!strcasecmp(extension, extensions[i]))
			return 1;
	return 0;
}

int stereograph_video_is_requested(const struct STEREOGRAPH_PARAMS *pParams)
{
	return pParams &&
	       (has_video_extension(pParams->Base_File_Name) ||
	        has_video_extension(pParams->Stereo_File_Name));
}

static int spawn_pipe_child(char *const arguments[], int child_stream,
                            int *parent_fd, pid_t *child)
{
	int descriptors[2];
	int error, actions_initialized = 0;
	posix_spawn_file_actions_t actions;

	if(pipe(descriptors) != 0) {
		perror("creating FFmpeg pipe");
		return -1;
	}
	error = posix_spawn_file_actions_init(&actions);
	if(error == 0)
		actions_initialized = 1;
	if(error == 0) {
		if(child_stream == STDOUT_FILENO)
			error = posix_spawn_file_actions_adddup2(&actions, descriptors[1], child_stream);
		else
			error = posix_spawn_file_actions_adddup2(&actions, descriptors[0], child_stream);
	}
	if(error == 0)
		error = posix_spawn_file_actions_addclose(&actions, descriptors[0]);
	if(error == 0)
		error = posix_spawn_file_actions_addclose(&actions, descriptors[1]);
	if(error == 0)
		error = posix_spawnp(child, arguments[0], &actions, NULL, arguments, environ);
	if(actions_initialized)
		posix_spawn_file_actions_destroy(&actions);
	if(error != 0) {
		close(descriptors[0]);
		close(descriptors[1]);
		fprintf(stderr, "cannot start %s: %s\n", arguments[0], strerror(error));
		return -1;
	}

	if(child_stream == STDOUT_FILENO) {
		close(descriptors[1]);
		*parent_fd = descriptors[0];
	} else {
		close(descriptors[0]);
		*parent_fd = descriptors[1];
	}
	return 0;
}

static int wait_for_child(pid_t child, const char *program)
{
	int status;

	while(waitpid(child, &status, 0) < 0) {
		if(errno == EINTR)
			continue;
		perror("waiting for FFmpeg");
		return -1;
	}
	if(!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "%s failed", program);
		if(WIFEXITED(status))
			fprintf(stderr, " (exit status %d)", WEXITSTATUS(status));
		else if(WIFSIGNALED(status))
			fprintf(stderr, " (signal %d)", WTERMSIG(status));
		fputc('\n', stderr);
		return -1;
	}
	return 0;
}

static int valid_frame_rate(const char *rate)
{
	char *end;
	unsigned long numerator, denominator;

	errno = 0;
	numerator = strtoul(rate, &end, 10);
	if(errno || end == rate || *end != '/' || numerator == 0)
		return 0;
	rate = end + 1;
	errno = 0;
	denominator = strtoul(rate, &end, 10);
	return !errno && end != rate && *end == '\0' && denominator != 0;
}

static int parse_frame_count(const char *value, unsigned long long *frames)
{
	char *end;
	unsigned long long parsed;

	errno = 0;
	parsed = strtoull(value, &end, 10);
	if(errno || end == value || *end != '\0' || parsed == 0)
		return 0;
	*frames = parsed;
	return 1;
}

static int probe_video_info(const char *input, char *rate, size_t rate_size,
                            unsigned long long *total_frames)
{
	char *arguments[] = {
		"ffprobe", "-v", "error", "-select_streams", "v:0",
		"-show_entries", "stream=avg_frame_rate,r_frame_rate,nb_frames",
		"-of", "default=noprint_wrappers=1", (char *)input, NULL
	};
	int output_fd, result = -1;
	pid_t child;
	FILE *output;
	size_t length;
	char candidate[128], *value, *equals;
	int has_average_rate = 0;

	*total_frames = 0;
	if(spawn_pipe_child(arguments, STDOUT_FILENO, &output_fd, &child) != 0)
		return -1;
	output = fdopen(output_fd, "r");
	if(!output) {
		perror("reading FFprobe output");
		close(output_fd);
		wait_for_child(child, "ffprobe");
		return -1;
	}
	while(fgets(candidate, sizeof(candidate), output)) {
		length = strcspn(candidate, "\r\n");
		candidate[length] = '\0';
		equals = strchr(candidate, '=');
		if(!equals)
			continue;
		*equals = '\0';
		value = equals + 1;
		if(!strcmp(candidate, "nb_frames")) {
			parse_frame_count(value, total_frames);
		} else if(!strcmp(candidate, "avg_frame_rate") ||
		          (!has_average_rate && !strcmp(candidate, "r_frame_rate"))) {
			if(valid_frame_rate(value) && strlen(value) < rate_size) {
				memcpy(rate, value, strlen(value) + 1);
				result = 0;
				if(!strcmp(candidate, "avg_frame_rate"))
					has_average_rate = 1;
			}
		}
	}
	if(result != 0) {
		fprintf(stderr, "ffprobe could not find a video stream in '%s'\n", input);
	}
	if(fclose(output) != 0) {
		perror("closing ffprobe output");
		result = -1;
	}
	if(wait_for_child(child, "ffprobe") != 0)
		result = -1;
	return result;
}

static int read_ppm_frame(FILE *input, struct GFX_DATA *frame)
{
	unsigned char header[8] = {0};
	size_t bytes = fread(header, 1, 2, input);

	if(bytes == 0 && feof(input))
		return 0;
	if(bytes != 2 || header[0] != 'P' || header[1] != '6') {
		fprintf(stderr, "FFmpeg produced an invalid or truncated PPM frame\n");
		return -1;
	}
	if(GFX_Read_PPM(input, header, frame) != 0)
		return -1;
	return 1;
}

static int same_file(const char *input, const char *output)
{
	struct stat input_stat, output_stat;

	if(!strcmp(input, output))
		return 1;
	return stat(input, &input_stat) == 0 && stat(output, &output_stat) == 0 &&
	       input_stat.st_dev == output_stat.st_dev &&
	       input_stat.st_ino == output_stat.st_ino;
}

static void release_video_gfx(struct STEREOGRAPH_PARAMS *pParams)
{
	free(pParams->GFX_Base[0].Data);
	pParams->GFX_Base[0].Data = NULL;
	free(pParams->GFX_Texture[0].Data);
	pParams->GFX_Texture[0].Data = NULL;
	free(pParams->GFX_Stereo.Data);
	pParams->GFX_Stereo.Data = NULL;
}

int stereograph_video_run(struct STEREOGRAPH_PARAMS *pParams)
{
	char frame_rate[64];
	char *decode_arguments[20];
	char *encode_arguments[32];
	struct sigaction ignore_sigpipe, old_sigpipe;
	FILE *decoded = NULL, *encoded = NULL;
	pid_t decoder = -1, encoder = -1;
	int decoded_fd = -1, encoded_fd = -1;
	int result = STEREOGRAPH_ERROR, frame_result, frame_error = 0;
	int frame_width = 0, frame_height = 0;
	int texture_ready = 0, decoder_status = -1, encoder_status = -1;
	int show_progress;
	unsigned long long frames = 0, total_frames = 0;
	size_t argument_count;

	if(!pParams->Base_File_Name || !pParams->Stereo_File_Name ||
	   !has_video_extension(pParams->Base_File_Name) ||
	   !has_video_extension(pParams->Stereo_File_Name)) {
		fprintf(stderr, "video mode requires a video input with -b and a video output with -o\n");
		return STEREOGRAPH_ERROR;
	}
	if(pParams->Renderer_Params.T_Layers != 0) {
		fprintf(stderr, "video input is not supported with transparent layers\n");
		return STEREOGRAPH_ERROR;
	}
	if(!pParams->Texture_File_Name && pParams->Texture_Width_To_Use <= 0) {
		fprintf(stderr, "video input requires -t texture or -w texture-width for a random texture\n");
		return STEREOGRAPH_ERROR;
	}
	if(same_file(pParams->Base_File_Name, pParams->Stereo_File_Name)) {
		fprintf(stderr, "video input and output must be different files\n");
		return STEREOGRAPH_ERROR;
	}
	if(probe_video_info(pParams->Base_File_Name, frame_rate, sizeof(frame_rate),
	                    &total_frames) != 0)
		return STEREOGRAPH_ERROR;

	if(pParams->Texture_File_Name) {
		if(GFX_Read_File(pParams->Texture_File_Name, pParams->GFX_Texture) != 0)
			goto cleanup;
		if(pParams->Texture_Width_To_Use > 0 &&
		   GFX_Resize(pParams->GFX_Texture, pParams->Texture_Width_To_Use) != 0)
			goto cleanup;
		texture_ready = 1;
	}

	argument_count = 0;
	decode_arguments[argument_count++] = "ffmpeg";
	decode_arguments[argument_count++] = "-hide_banner";
	decode_arguments[argument_count++] = "-loglevel";
	decode_arguments[argument_count++] = "error";
	decode_arguments[argument_count++] = "-nostdin";
	decode_arguments[argument_count++] = "-i";
	decode_arguments[argument_count++] = pParams->Base_File_Name;
	decode_arguments[argument_count++] = "-map";
	decode_arguments[argument_count++] = "0:v:0";
	decode_arguments[argument_count++] = "-vsync";
	decode_arguments[argument_count++] = "0";
	decode_arguments[argument_count++] = "-f";
	decode_arguments[argument_count++] = "image2pipe";
	decode_arguments[argument_count++] = "-vcodec";
	decode_arguments[argument_count++] = "ppm";
	decode_arguments[argument_count++] = "pipe:1";
	decode_arguments[argument_count] = NULL;

	argument_count = 0;
	encode_arguments[argument_count++] = "ffmpeg";
	encode_arguments[argument_count++] = "-hide_banner";
	encode_arguments[argument_count++] = "-loglevel";
	encode_arguments[argument_count++] = "error";
	encode_arguments[argument_count++] = "-y";
	encode_arguments[argument_count++] = "-f";
	encode_arguments[argument_count++] = "image2pipe";
	encode_arguments[argument_count++] = "-framerate";
	encode_arguments[argument_count++] = frame_rate;
	encode_arguments[argument_count++] = "-vcodec";
	encode_arguments[argument_count++] = "ppm";
	encode_arguments[argument_count++] = "-i";
	encode_arguments[argument_count++] = "pipe:0";
	encode_arguments[argument_count++] = "-i";
	encode_arguments[argument_count++] = pParams->Base_File_Name;
	encode_arguments[argument_count++] = "-map";
	encode_arguments[argument_count++] = "0:v:0";
	encode_arguments[argument_count++] = "-map";
	encode_arguments[argument_count++] = "1:a?";
	encode_arguments[argument_count++] = "-map_metadata";
	encode_arguments[argument_count++] = "1";
	encode_arguments[argument_count++] = "-shortest";
	encode_arguments[argument_count++] = pParams->Stereo_File_Name;
	encode_arguments[argument_count] = NULL;

	memset(&ignore_sigpipe, 0, sizeof(ignore_sigpipe));
	ignore_sigpipe.sa_handler = SIG_IGN;
	sigemptyset(&ignore_sigpipe.sa_mask);
	if(sigaction(SIGPIPE, &ignore_sigpipe, &old_sigpipe) != 0) {
		perror("ignoring broken video pipe");
		goto cleanup;
	}

	if(spawn_pipe_child(encode_arguments, STDIN_FILENO, &encoded_fd, &encoder) != 0)
		goto restore_signal;
	encoded = fdopen(encoded_fd, "w");
	if(!encoded) {
		perror("opening FFmpeg encoder pipe");
		close(encoded_fd);
		encoded_fd = -1;
		goto wait_encoder;
	}
	encoded_fd = -1;

	if(spawn_pipe_child(decode_arguments, STDOUT_FILENO, &decoded_fd, &decoder) != 0)
		goto close_encoder;
	decoded = fdopen(decoded_fd, "r");
	if(!decoded) {
		perror("opening FFmpeg decoder pipe");
		close(decoded_fd);
		decoded_fd = -1;
		goto close_decoder;
	}
	decoded_fd = -1;

	show_progress = isatty(STDERR_FILENO);
	while((frame_result = read_ppm_frame(decoded, pParams->GFX_Base)) > 0) {
		if(!frames) {
			frame_width = pParams->GFX_Base->Width;
			frame_height = pParams->GFX_Base->Height;
			if(!texture_ready) {
				if(pParams->Texture_Width_To_Use >= frame_width) {
					fprintf(stderr, "random texture width must be smaller than video width (%d)\n",
					        frame_width);
					frame_error = 1;
					break;
				}
				if(GFX_Generate_RandomTexture(pParams->GFX_Texture,
				                              pParams->Texture_Width_To_Use,
				                              frame_height, pParams->Texture_Type) != 0) {
					frame_error = 1;
					break;
				}
				texture_ready = 1;
			}
		} else if(pParams->GFX_Base->Width != frame_width ||
		          pParams->GFX_Base->Height != frame_height) {
			fprintf(stderr, "video frame dimensions changed during decoding\n");
			free(pParams->GFX_Base->Data);
			pParams->GFX_Base->Data = NULL;
			frame_error = 1;
			break;
		}

		if(pParams->Base_Invert && GFX_Invert(pParams->GFX_Base) != 0) {
			free(pParams->GFX_Base->Data);
			pParams->GFX_Base->Data = NULL;
			frame_error = 1;
			break;
		}
		pParams->Video_Output = encoded;
		if(stereograph_gfx_process(pParams) != 0) {
			free(pParams->GFX_Base->Data);
			pParams->GFX_Base->Data = NULL;
			pParams->Video_Output = NULL;
			frame_error = 1;
			break;
		}
		pParams->Video_Output = NULL;
		free(pParams->GFX_Base->Data);
		pParams->GFX_Base->Data = NULL;
		frames++;
		if(show_progress) {
			if(total_frames)
				fprintf(stderr, "\rRendered frame %llu/%llu", frames, total_frames);
			else
				fprintf(stderr, "\rRendered frame %llu", frames);
			fflush(stderr);
		} else if(frames == 1 || frames % 25 == 0 ||
		          (total_frames && frames == total_frames)) {
			if(total_frames)
				fprintf(stderr, "Rendered frame %llu/%llu\n", frames, total_frames);
			else
				fprintf(stderr, "Rendered frame %llu\n", frames);
		}
	}
	if(show_progress && frames)
		fputc('\n', stderr);
	if(frame_result < 0 || frame_error)
		goto close_decoder;
	if(ferror(decoded)) {
		fprintf(stderr, "error reading decoded video frames\n");
		goto close_decoder;
	}
	if(!frames) {
		fprintf(stderr, "video contains no decodable frames\n");
		goto close_decoder;
	}
	if(fclose(decoded) != 0) {
		decoded = NULL;
		perror("closing FFmpeg decoder pipe");
		wait_for_child(decoder, "ffmpeg decoder");
		decoder = -1;
		goto close_encoder;
	}
	decoded = NULL;
	decoder_status = wait_for_child(decoder, "ffmpeg decoder");
	decoder = -1;
	if(decoder_status != 0)
		goto close_encoder;

	if(fclose(encoded) != 0) {
		encoded = NULL;
		perror("closing FFmpeg encoder pipe");
		goto wait_encoder;
	}
	encoded = NULL;
	encoder_status = wait_for_child(encoder, "ffmpeg encoder");
	encoder = -1;
	if(encoder_status == 0)
		result = 0;
	goto restore_signal;

close_decoder:
	if(decoded) {
		fclose(decoded);
		decoded = NULL;
	}
	if(decoder > 0) {
		wait_for_child(decoder, "ffmpeg decoder");
		decoder = -1;
	}
close_encoder:
	if(encoded) {
		fclose(encoded);
		encoded = NULL;
	}
wait_encoder:
	if(encoder > 0) {
		wait_for_child(encoder, "ffmpeg encoder");
		encoder = -1;
	}
restore_signal:
	if(sigaction(SIGPIPE, &old_sigpipe, NULL) != 0)
		perror("restoring SIGPIPE handler");
cleanup:
	if(decoded_fd >= 0)
		close(decoded_fd);
	if(encoded_fd >= 0)
		close(encoded_fd);
	pParams->Video_Output = NULL;
	release_video_gfx(pParams);
	return result;
}
