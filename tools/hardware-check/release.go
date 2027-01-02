// SPDX-License-Identifier: MIT
package main

import (
	"archive/tar"
	"archive/zip"
	"compress/gzip"
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"runtime"
	"strings"
	"time"
)

// Public verification key published in summythq/anathema,
// crates/anathema-flash/src/sums.rs. Never take a key from the download.
const releaseKey = "bo++Osqea+ROdaIokT0764V8K63te7v+SF35kVCUTZw="
const releaseRepo = "summythq/anathema"
const releaseHome = "https://github.com/" + releaseRepo + "/releases"
const referenceVersion = "0.1.5"
const maxBundle = 256 << 20
const maxProgram = 64 << 20

var stableVersion = regexp.MustCompile("^(0|[1-9][0-9]{0,4})[.](0|[1-9][0-9]{0,4})[.](0|[1-9][0-9]{0,4})$")
var shaPattern = regexp.MustCompile("^[0-9a-f]{64}$")
var errRelease = errors.New("No compatible stable installer was found on GitHub. Check the official releases and try again.")
var errSignature = errors.New("The Anathema release signature or file list could not be verified. Download stopped.")
var errDownload = errors.New("The download stopped early. Check your connection and free disk space, then try again.")
var errPackage = errors.New("The installer package did not match the signed release. No program was started.")

// The only information accepted from the release API is a numeric tag and
// asset sizes. All filenames, URLs and executable paths are constructed here.
type releaseInfo struct {
	Version                 string
	BundleBytes, ImageBytes int64
}

func (r releaseInfo) image() string {
	return "anathema-online-installer-" + r.Version + "-x86_64.img.zst"
}
func (r releaseInfo) bundle() string {
	if runtime.GOOS == "windows" {
		return "Anathema-windows-x64-" + r.Version + ".zip"
	}
	return "Anathema-linux-" + r.Version + ".tar.gz"
}
func programName() string {
	if runtime.GOOS == "windows" {
		return "anathema-flash.exe"
	}
	return "anathema-flash"
}

func latestInstaller(ctx context.Context) (releaseInfo, error) {
	body, err := remote(ctx, "https://api.github.com/repos/"+releaseRepo+"/releases/latest")
	if err != nil {
		return releaseInfo{}, errors.New("Could not check the latest Anathema installer. Check your connection and try again.")
	}
	defer body.Close()
	return readRelease(body)
}
func readRelease(rd io.Reader) (releaseInfo, error) {
	var item struct {
		Tag               string `json:"tag_name"`
		Draft, Prerelease bool
		Assets            []struct {
			Name string
			Size int64
		}
	}
	if err := json.NewDecoder(io.LimitReader(rd, 2<<20)).Decode(&item); err != nil || item.Draft || item.Prerelease {
		return releaseInfo{}, errRelease
	}
	v, ok := strings.CutPrefix(item.Tag, "installer-v")
	if !ok || !stableVersion.MatchString(v) {
		return releaseInfo{}, errRelease
	}
	r := releaseInfo{Version: v}
	sizes := map[string]int64{}
	for _, a := range item.Assets {
		if _, seen := sizes[a.Name]; seen {
			return releaseInfo{}, errRelease
		}
		sizes[a.Name] = a.Size
	}
	r.BundleBytes = sizes[r.bundle()]
	r.ImageBytes = sizes[r.image()]
	if r.BundleBytes <= 0 || r.BundleBytes > maxBundle || r.ImageBytes <= 0 || r.ImageBytes > 2<<30 || sizes["SHA256SUMS"] <= 0 || sizes["SHA256SUMS.sig"] <= 0 {
		return releaseInfo{}, errRelease
	}
	return r, nil
}

func (r releaseInfo) asset(ctx context.Context, name string) (io.ReadCloser, error) {
	if !stableVersion.MatchString(r.Version) || (name != "SHA256SUMS" && name != "SHA256SUMS.sig" && name != r.bundle() && name != r.image() && name != "installer-manifest.json") {
		return nil, errRelease
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, releaseHome+"/download/installer-v"+r.Version+"/"+name, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("User-Agent", "Anathema-Hardware-Check/"+version)
	client := &http.Client{Timeout: 15 * time.Minute, CheckRedirect: func(req *http.Request, via []*http.Request) error {
		if len(via) > 4 || req.URL.Scheme != "https" || req.URL.User != nil {
			return http.ErrUseLastResponse
		}
		switch req.URL.Host {
		case "github.com", "release-assets.githubusercontent.com", "objects.githubusercontent.com":
			return nil
		}
		return http.ErrUseLastResponse
	}}
	resp, err := client.Do(req)
	if err != nil {
		return nil, errors.New("Could not download " + name + " from GitHub. Check your connection.")
	}
	if resp.StatusCode != 200 {
		resp.Body.Close()
		return nil, fmt.Errorf("GitHub returned HTTP %d for %s. Try again later.", resp.StatusCode, name)
	}
	return resp.Body, nil
}
func (r releaseInfo) smallAsset(ctx context.Context, name string) ([]byte, error) {
	b, err := r.asset(ctx, name)
	if err != nil {
		return nil, err
	}
	defer b.Close()
	data, err := io.ReadAll(io.LimitReader(b, 65537))
	if err != nil || len(data) > 65536 {
		return nil, errSignature
	}
	return data, nil
}
func (r releaseInfo) verifiedSums(body, encoded []byte) (map[string]string, error) {
	key, err := base64.StdEncoding.DecodeString(releaseKey)
	if err != nil || len(key) != ed25519.PublicKeySize {
		return nil, errSignature
	}
	sig, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(encoded)))
	if err != nil || !ed25519.Verify(key, body, sig) {
		return nil, errSignature
	}
	lines := strings.Split(strings.TrimSpace(string(body)), "\n")
	if strings.TrimSpace(lines[0]) != "version: "+r.Version {
		return nil, errSignature
	}
	sums := map[string]string{}
	for _, row := range lines[1:] {
		fields := strings.Fields(row)
		if len(fields) != 2 || !shaPattern.MatchString(fields[0]) || sums[fields[1]] != "" {
			return nil, errSignature
		}
		sums[fields[1]] = fields[0]
	}
	if sums[r.bundle()] == "" || sums[r.image()] == "" {
		return nil, errSignature
	}
	return sums, nil
}
func (r releaseInfo) signatures(ctx context.Context, dir string) (map[string]string, error) {
	body, err := r.smallAsset(ctx, "SHA256SUMS")
	if err != nil {
		return nil, err
	}
	sig, err := r.smallAsset(ctx, "SHA256SUMS.sig")
	if err != nil {
		return nil, err
	}
	sums, err := r.verifiedSums(body, sig)
	if err != nil {
		return nil, err
	}
	files := map[string][]byte{"SHA256SUMS": body, "SHA256SUMS.sig": sig}
	const manifest = "installer-manifest.json"
	if want := sums[manifest]; want != "" {
		data, e := r.smallAsset(ctx, manifest)
		if e != nil {
			return nil, e
		}
		if fmt.Sprintf("%x", sha256.Sum256(data)) != want {
			return nil, errSignature
		}
		files[manifest] = data
	}
	for name, contents := range files {
		if e := os.WriteFile(filepath.Join(dir, name), contents, 0600); e != nil {
			return nil, e
		}
	}
	return sums, nil
}

type byteCounter struct {
	n    int64
	show func(int64)
}

func (c *byteCounter) Write(p []byte) (int, error) {
	c.n += int64(len(p))
	c.show(c.n)
	return len(p), nil
}

// Download into a fresh private directory. Keep the archive handle open
// from hashing through unpacking. No other file in the bundle is installed.
func (r releaseInfo) getProgram(ctx context.Context, dir, want string, show func(int64)) (string, string, error) {
	b, err := r.asset(ctx, r.bundle())
	if err != nil {
		return "", "", err
	}
	defer b.Close()
	f, err := os.CreateTemp(dir, "bundle-")
	if err != nil {
		return "", "", err
	}
	defer os.Remove(f.Name())
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(io.MultiWriter(f, h, &byteCounter{show: show}), io.LimitReader(b, r.BundleBytes+1))
	if err != nil || n < r.BundleBytes {
		return "", "", errDownload
	}
	if n != r.BundleBytes || hex.EncodeToString(h.Sum(nil)) != want {
		return "", "", errPackage
	}
	if ctx.Err() != nil {
		return "", "", ctx.Err()
	}
	return r.unpack(f, dir)
}
func (r releaseInfo) unpack(f *os.File, dir string) (string, string, error) {
	if _, err := f.Seek(0, io.SeekStart); err != nil {
		return "", "", err
	}
	name := programName()
	dest := filepath.Join(dir, name)
	save := func(reader io.Reader, size int64) (string, string, error) {
		if size < 1 || size > maxProgram {
			return "", "", errPackage
		}
		out, err := os.OpenFile(dest, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0700)
		if err != nil {
			return "", "", err
		}
		h := sha256.New()
		n, err := io.Copy(io.MultiWriter(out, h), io.LimitReader(reader, size+1))
		closeErr := out.Close()
		if err != nil || closeErr != nil || n != size {
			return "", "", errPackage
		}
		if err = recordOrigin(dest, releaseHome+"/download/installer-v"+r.Version+"/"+r.bundle()); err != nil {
			return "", "", err
		}
		return dest, hex.EncodeToString(h.Sum(nil)), nil
	}
	if runtime.GOOS == "windows" {
		z, err := zip.NewReader(f, r.BundleBytes)
		if err != nil {
			return "", "", errPackage
		}
		for _, a := range z.File {
			if a.Name != "files/"+name || !a.Mode().IsRegular() {
				continue
			}
			stream, e := a.Open()
			if e != nil {
				return "", "", e
			}
			defer stream.Close()
			return save(stream, int64(a.UncompressedSize64))
		}
	} else {
		gz, err := gzip.NewReader(f)
		if err != nil {
			return "", "", errPackage
		}
		defer gz.Close()
		t := tar.NewReader(io.LimitReader(gz, 2*maxBundle))
		for {
			a, e := t.Next()
			if e != nil {
				return "", "", errPackage
			}
			if a.Name == "anathema-installer-linux-"+r.Version+"/files/"+name && a.Typeflag == tar.TypeReg {
				return save(t, a.Size)
			}
		}
	}
	return "", "", errPackage
}
func matchesFile(name, want string, limit int64) bool {
	if !shaPattern.MatchString(want) {
		return false
	}
	fi, err := os.Lstat(name)
	if err != nil || !fi.Mode().IsRegular() || fi.Size() < 1 || fi.Size() > limit {
		return false
	}
	f, err := os.Open(name)
	if err != nil {
		return false
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, io.LimitReader(f, limit+1))
	return err == nil && n == fi.Size() && hex.EncodeToString(h.Sum(nil)) == want
}

// Use the same HTTPS client for the bundle and image on both platforms.
// The helper then rechecks the signed index, minimum app version and cached
// image using its built-in release key. No local source is selectable.
func (r releaseInfo) stageImage(ctx context.Context, cache, want string, show func(int64)) error {
	dst := filepath.Join(cache, r.image())
	if matchesFile(dst, want, r.ImageBytes) {
		return nil
	}
	b, err := r.asset(ctx, r.image())
	if err != nil {
		return err
	}
	defer b.Close()
	f, err := os.CreateTemp(cache, "image-")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	h := sha256.New()
	n, e := io.Copy(io.MultiWriter(f, h, &byteCounter{show: show}), io.LimitReader(b, r.ImageBytes+1))
	closeErr := f.Close()
	if e != nil || closeErr != nil || n < r.ImageBytes {
		return errDownload
	}
	if n != r.ImageBytes || hex.EncodeToString(h.Sum(nil)) != want {
		return errPackage
	}
	return os.Rename(f.Name(), dst)
}
