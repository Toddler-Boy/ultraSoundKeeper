#include <array>

#include <windows.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <objbase.h>
#include <propidl.h>
#include <spatialaudioclient.h>

#include "Stream.h"

//-----------------------------------------------------------------------------

namespace
{
	constexpr auto	retryMilliseconds = DWORD ( 1000 );

	// One static object is enough to keep the encoder running; front left exists in every speaker layout
	constexpr auto	spatialObject = AudioObjectType_FrontLeft;

	template <class T>
	void release ( T*& object )
	{
		if ( object != nullptr )
			object->Release ();
		object = nullptr;
	}
}
//-----------------------------------------------------------------------------

bool Stream::start ( IMMDevice* device, const config::Settings* live, Kind streamKind, Stream* spatialCompanion )
{
	endpoint = device;
	endpoint->AddRef ();
	settings = live;
	kind = streamKind;
	companion = spatialCompanion;
	state = {};

	stopEvent = CreateEventW ( nullptr, TRUE, FALSE, nullptr );
	wakeEvent = CreateEventW ( nullptr, FALSE, FALSE, nullptr );
	retryEvent = CreateEventW ( nullptr, FALSE, FALSE, nullptr );
	bufferEvent = CreateEventW ( nullptr, FALSE, FALSE, nullptr );

	const auto	hasEvents = stopEvent != nullptr && wakeEvent != nullptr && retryEvent != nullptr && bufferEvent != nullptr;
	thread = hasEvents ? CreateThread ( nullptr, 0, threadEntry, this, 0, nullptr ) : nullptr;

	if ( thread == nullptr )
		stop ();

	return thread != nullptr;
}

void Stream::stop ()
{
	if ( thread != nullptr )
	{
		SetEvent ( stopEvent );
		WaitForSingleObject ( thread, INFINITE );
		CloseHandle ( thread );
	}

	for ( auto* handle : { &thread, &stopEvent, &wakeEvent, &retryEvent, &bufferEvent } )
	{
		if ( *handle != nullptr )
			CloseHandle ( *handle );
		*handle = nullptr;
	}

	if ( endpoint != nullptr )
		endpoint->Release ();
	endpoint = nullptr;
}

void Stream::wake ()
{
	SetEvent ( wakeEvent );
}

HRESULT Stream::QueryInterface ( REFIID id, void** object )
{
	if ( object == nullptr )
		return E_POINTER;

	if ( id != IID_IUnknown && id != __uuidof ( IAudioSessionEvents ) )
	{
		*object = nullptr;
		return E_NOINTERFACE;
	}

	*object = static_cast<IAudioSessionEvents*> ( this );
	return S_OK;
}

// The keeper owns the stream and unregisters it before destroying it, so there is nothing to count
ULONG Stream::AddRef ()
{
	return 1;
}

ULONG Stream::Release ()
{
	return 1;
}

// Whatever the reason (format change, exclusive-mode app, device gone), reopening is the right answer; a device that
// is gone for good gets the keeper's restart on top
HRESULT Stream::OnSessionDisconnected ( AudioSessionDisconnectReason )
{
	SetEvent ( retryEvent );
	return S_OK;
}
//-----------------------------------------------------------------------------

DWORD WINAPI Stream::threadEntry ( void* stream )
{
	static_cast<Stream*> ( stream )->run ();
	return 0;
}

void Stream::run ()
{
	if ( FAILED ( CoInitializeEx ( nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE ) ) )
		return;

	auto		task = DWORD ( 0 );
	const auto	mmcss = AvSetMmThreadCharacteristicsW ( L"Audio", &task );

	for ( ;; )
	{
		if ( play () == Outcome::stopped )
			break;

		const auto	handles = std::array { stopEvent, wakeEvent };
		if ( WaitForMultipleObjects ( 2, handles.data (), FALSE, isSpatial () ? INFINITE : retryMilliseconds ) == WAIT_OBJECT_0 )
			break;
	}

	if ( mmcss != nullptr )
		AvRevertMmThreadCharacteristics ( mmcss );

	CoUninitialize ();
}

Stream::Outcome Stream::play ()
{
	auto	session = Session {};
	auto	outcome = open ( session );
	if ( outcome == Outcome::playing )
		outcome = loop ( session );

	close ( session );
	return outcome;
}

Stream::Outcome Stream::open ( Session& session )
{
	return isSpatial () ? openSpatial ( session ) : openShared ( session );
}

// Fails while spatial sound is off for the endpoint
Stream::Outcome Stream::openSpatial ( Session& session )
{
	if ( FAILED ( endpoint->Activate ( __uuidof ( ISpatialAudioClient ), CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void**> ( &session.spatialClient ) ) ) )
		return Outcome::retry;

	auto*	formats = static_cast<IAudioFormatEnumerator*> ( nullptr );
	if ( FAILED ( session.spatialClient->GetSupportedAudioObjectFormatEnumerator ( &formats ) ) )
		return Outcome::retry;

	// The format belongs to the enumerator
	auto*	objectFormat = static_cast<WAVEFORMATEX*> ( nullptr );
	auto	result = formats->GetFormat ( 0, &objectFormat );
	if ( SUCCEEDED ( result ) )
	{
		format.sampleRate = int ( objectFormat->nSamplesPerSec );
		session.spatialClient->GetMaxFrameCount ( objectFormat, &session.bufferFrames );

		auto	params = SpatialAudioObjectRenderStreamActivationParams {};
		params.ObjectFormat = objectFormat;
		params.StaticObjectTypeMask = spatialObject;
		params.Category = AudioCategory_GameEffects;
		params.EventHandle = bufferEvent;

		auto	activation = PROPVARIANT {};
		activation.vt = VT_BLOB;
		activation.blob.cbSize = sizeof ( params );
		activation.blob.pBlobData = reinterpret_cast<BYTE*> ( &params );

		result = session.spatialClient->ActivateSpatialAudioStream ( &activation, IID_PPV_ARGS ( &session.spatialStream ) );
	}
	formats->Release ();

	if ( FAILED ( result )
		 || FAILED ( session.spatialStream->ActivateSpatialAudioObject ( spatialObject, &session.object ) )
		 || FAILED ( session.spatialStream->Start () ) )
		return Outcome::retry;

	return Outcome::playing;
}

Stream::Outcome Stream::openShared ( Session& session )
{
	if ( FAILED ( endpoint->Activate ( __uuidof ( IAudioClient2 ), CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void**> ( &session.client ) ) ) )
		return Outcome::retry;

	// Spatial sound dips all other audio for a second whenever an input device connects or disconnects,
	// unless a stream of the game category is open
	auto	properties = AudioClientProperties {};
	properties.cbSize = sizeof ( properties );
	properties.eCategory = AudioCategory_GameEffects;
	if ( FAILED ( session.client->SetClientProperties ( &properties ) ) )
		return Outcome::retry;

	format.output16Bit = outputIs16Bit ();

	// The shared-mode mix is float32 on every Windows since Vista, anything else is not worth handling
	auto*	mix = static_cast<WAVEFORMATEX*> ( nullptr );
	if ( FAILED ( session.client->GetMixFormat ( &mix ) ) )
		return Outcome::retry;

	const auto	isFloat = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT
						|| ( mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && reinterpret_cast<WAVEFORMATEXTENSIBLE*> ( mix )->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT );
	format.sampleRate = int ( mix->nSamplesPerSec );
	format.channels = mix->nChannels;

	// A zero buffer request gets the engine's smallest, so a changed setting is heard within a period or two
	const auto	result = isFloat && mix->wBitsPerSample == 32
						 ? session.client->Initialize ( AUDCLNT_SHAREMODE_SHARED,
														AUDCLNT_STREAMFLAGS_NOPERSIST | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
														0, 0, mix, nullptr )
						 : E_FAIL;
	CoTaskMemFree ( mix );

	// An exclusive-mode app holds the device (ASIO reports busy instead); it gets retried until it lets go
	if ( result == AUDCLNT_E_DEVICE_IN_USE || result == HRESULT_FROM_WIN32 ( ERROR_BUSY ) )
		return Outcome::retry;
	if ( FAILED ( result ) )
		return Outcome::retry;

	if ( FAILED ( session.client->GetBufferSize ( &session.bufferFrames ) )
		 || FAILED ( session.client->SetEventHandle ( bufferEvent ) )
		 || FAILED ( session.client->GetService ( IID_PPV_ARGS ( &session.render ) ) )
		 || FAILED ( session.client->GetService ( IID_PPV_ARGS ( &session.control ) ) ) )
		return Outcome::retry;

	session.registered = SUCCEEDED ( session.control->RegisterAudioSessionNotification ( this ) );

	if ( ! fill ( session ) || FAILED ( session.client->Start () ) )
		return Outcome::retry;

	if ( companion != nullptr )
		companion->wake ();

	return Outcome::playing;
}

// The engine signals bufferEvent each period that frees space; the timeout only covers a stalled engine.
// Open only never feeds the shared stream, that loop waits for stop or retry alone
Stream::Outcome Stream::loop ( const Session& session )
{
	const auto	handles = std::array { stopEvent, retryEvent, bufferEvent };
	const auto	feeding = isSpatial () || settings->mode != config::Mode::openOnly;
	const auto	timeout = DWORD ( session.bufferFrames * 2000ull / format.sampleRate );

	for ( ;; )
	{
		const auto	result = WaitForMultipleObjects ( feeding ? 3 : 2, handles.data (), FALSE, feeding ? timeout : INFINITE );
		if ( result == WAIT_OBJECT_0 )
			return Outcome::stopped;
		if ( result == WAIT_OBJECT_0 + 1 || result == WAIT_FAILED )
			return Outcome::retry;

		if ( ! fill ( session ) )
			return Outcome::retry;
	}
}

bool Stream::fill ( const Session& session )
{
	return isSpatial () ? fillSpatial ( session ) : fillShared ( session );
}

bool Stream::fillSpatial ( const Session& session )
{
	auto	available = UINT32 ( 0 );
	auto	frames = UINT32 ( 0 );
	if ( FAILED ( session.spatialStream->BeginUpdatingAudioObjects ( &available, &frames ) ) )
		return false;

	auto*	data = static_cast<BYTE*> ( nullptr );
	auto	length = UINT32 ( 0 );
	const auto	fetched = SUCCEEDED ( session.object->GetBuffer ( &data, &length ) );
	if ( fetched )
		ZeroMemory ( data, length );

	return SUCCEEDED ( session.spatialStream->EndUpdatingAudioObjects () ) && fetched;
}

bool Stream::fillShared ( const Session& session )
{
	auto	padding = UINT32 ( 0 );
	if ( FAILED ( session.client->GetCurrentPadding ( &padding ) ) )
		return false;

	const auto	frames = session.bufferFrames - padding;
	if ( frames == 0 )
		return true;

	auto*	data = static_cast<BYTE*> ( nullptr );
	if ( FAILED ( session.render->GetBuffer ( frames, &data ) ) )
		return false;

	const auto	written = generator::render ( state, *settings, format, reinterpret_cast<float*> ( data ), int ( frames ) );
	return SUCCEEDED ( session.render->ReleaseBuffer ( frames, written ? 0 : AUDCLNT_BUFFERFLAGS_SILENT ) );
}

void Stream::close ( Session& session )
{
	if ( session.client != nullptr )
		session.client->Stop ();
	if ( session.registered )
		session.control->UnregisterAudioSessionNotification ( this );

	if ( session.spatialStream != nullptr )
		session.spatialStream->Stop ();

	release ( session.control );
	release ( session.render );
	release ( session.client );
	release ( session.object );
	release ( session.spatialStream );
	release ( session.spatialClient );

	session = {};
}

// WASAPI reports 24-bit outputs as 32 and Dolby passthrough as not PCM at all; only true 16-bit outputs need the larger step
bool Stream::outputIs16Bit () const
{
	auto*	store = static_cast<IPropertyStore*> ( nullptr );
	if ( FAILED ( endpoint->OpenPropertyStore ( STGM_READ, &store ) ) )
		return false;

	auto	value = PROPVARIANT {};
	auto	is16Bit = false;
	if ( SUCCEEDED ( store->GetValue ( PKEY_AudioEngine_DeviceFormat, &value ) ) && value.vt == VT_BLOB )
	{
		const auto*	output = reinterpret_cast<const WAVEFORMATEX*> ( value.blob.pBlobData );
		const auto	isPcm = output->wFormatTag == WAVE_FORMAT_PCM
							|| ( output->wFormatTag == WAVE_FORMAT_EXTENSIBLE && reinterpret_cast<const WAVEFORMATEXTENSIBLE*> ( output )->SubFormat == KSDATAFORMAT_SUBTYPE_PCM );
		is16Bit = isPcm && output->wBitsPerSample == 16;
	}

	PropVariantClear ( &value );
	store->Release ();
	return is16Bit;
}
//-----------------------------------------------------------------------------
