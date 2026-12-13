#pragma once

#include <windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include "Config.h"
#include "Generator.h"

//-----------------------------------------------------------------------------

struct ISpatialAudioClient;
struct ISpatialAudioObject;
struct ISpatialAudioObjectRenderStream;

// One event-driven WASAPI render stream on one endpoint, fed on its own thread: the shared-mode stream the generator
// plays into (it reads its parameters from settings every buffer), or a spatial stream holding one silent object,
// which keeps the spatial sound encoder running. Made with heap::create; nothing runs a constructor otherwise

class Stream final : public IAudioSessionEvents
{
public:
	enum class Kind
	{
		shared,
		spatial
	};

	// companion = the spatial stream on the same endpoint, woken whenever this one opens; it must outlive this stream
	bool start ( IMMDevice* endpoint, const config::Settings* settings, Kind kind, Stream* companion = nullptr );
	void stop ();

	// A spatial stream that could not open sleeps until this: spatial sound may have been switched on
	void wake ();

	HRESULT STDMETHODCALLTYPE QueryInterface ( REFIID id, void** object ) override;
	ULONG STDMETHODCALLTYPE AddRef () override;
	ULONG STDMETHODCALLTYPE Release () override;

	HRESULT STDMETHODCALLTYPE OnDisplayNameChanged ( LPCWSTR, LPCGUID ) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnIconPathChanged ( LPCWSTR, LPCGUID ) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged ( float, BOOL, LPCGUID ) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged ( DWORD, float[], DWORD, LPCGUID ) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnGroupingParamChanged ( LPCGUID, LPCGUID ) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnStateChanged ( AudioSessionState ) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnSessionDisconnected ( AudioSessionDisconnectReason reason ) override;

private:
	// Anything but stopped is tried again: the shared stream a second later (devices come back, exclusive-mode apps
	// finish), the spatial stream when woken
	enum class Outcome
	{
		playing,
		stopped,
		retry
	};

	struct Session
	{
		IAudioClient2*			client;
		IAudioRenderClient*		render;
		IAudioSessionControl*	control;
		bool					registered;
		UINT32					bufferFrames;

		ISpatialAudioClient*				spatialClient;
		ISpatialAudioObjectRenderStream*	spatialStream;
		ISpatialAudioObject*				object;
	};

	static DWORD WINAPI threadEntry ( void* stream );
	void run ();
	Outcome play ();
	Outcome open ( Session& session );
	Outcome openShared ( Session& session );
	Outcome openSpatial ( Session& session );
	Outcome loop ( const Session& session );
	bool fill ( const Session& session );
	bool fillShared ( const Session& session );
	bool fillSpatial ( const Session& session );
	void close ( Session& session );
	bool outputIs16Bit () const;
	[[ nodiscard ]] bool isSpatial () const { return kind == Kind::spatial; }

	IMMDevice*				endpoint;
	const config::Settings*	settings;
	Kind					kind;
	Stream*					companion;
	HANDLE					thread;
	HANDLE					stopEvent;
	HANDLE					wakeEvent;
	HANDLE					retryEvent;
	HANDLE					bufferEvent;
	generator::Format		format;
	generator::State		state;
};
//-----------------------------------------------------------------------------
